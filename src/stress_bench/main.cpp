#include "MuPdfEngine.h"
#include "AnnotationStore.h"
#include "AppStateStore.h"
#include "PageLayout.h"
#include "StrokeGeometry.h"
#include "StrokeSplitter.h"

#pragma warning(push)
#pragma warning(disable : 4100 4611)
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#pragma warning(pop)

#include <Windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "psapi.lib")

namespace
{

double WorkingSetMB()
{
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
    {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
    return 0.0;
}

// Generates a valid, standards-compliant multi-page PDF with text and vector content
// for 500-page scroll/zoom benchmarking.
bool GenerateSyntheticPdf(const std::filesystem::path& outPath, int pageCount)
{
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        std::cerr << "Failed to open output file: " << outPath.string() << "\n";
        return false;
    }

    std::vector<size_t> offsets;
    offsets.push_back(0); // Object 0 (free)

    auto writeStr = [&](const std::string& s)
    {
        out.write(s.data(), static_cast<std::streamsize>(s.size()));
    };

    auto beginObj = [&](int objNum)
    {
        offsets.resize(std::max(offsets.size(), static_cast<size_t>(objNum + 1)), 0);
        offsets[objNum] = static_cast<size_t>(out.tellp());
        writeStr(std::to_string(objNum) + " 0 obj\n");
    };

    writeStr("%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");

    // 1: Catalog, 2: Pages, 3: Font (Helvetica)
    // Page i (0-based): Page obj = 4 + 2*i, Content stream obj = 5 + 2*i
    beginObj(1);
    writeStr("<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");

    beginObj(2);
    writeStr("<< /Type /Pages /Count " + std::to_string(pageCount) + " /Kids [");
    for (int i = 0; i < pageCount; ++i)
    {
        writeStr(std::to_string(4 + 2 * i) + " 0 R ");
    }
    writeStr("] >>\nendobj\n");

    beginObj(3);
    writeStr("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n");

    for (int i = 0; i < pageCount; ++i)
    {
        const int pageObj = 4 + 2 * i;
        const int contentObj = 5 + 2 * i;

        std::ostringstream stream;
        // Soft header bar
        stream << "0.93 0.95 0.98 rg 48 712 516 42 re f\n";
        // Border frame
        stream << "0.75 0.78 0.84 RG 0.75 w 48 48 516 706 re S\n";
        // Title
        stream << "0.1 0.12 0.16 rg BT /F1 18 Tf 64 726 Td (brink Stress Benchmark - Page "
               << (i + 1) << " of " << pageCount << ") Tj ET\n";

        // Vector grid + body text lines
        stream << "0.2 0.2 0.2 rg BT /F1 11 Tf 64 684 Td 16 TL\n";
        for (int line = 0; line < 36; ++line)
        {
            stream << "(Line " << (line + 1)
                   << " on page " << (i + 1)
                   << ": The quick brown fox jumps over the lazy dog 0123456789 - MuPDF display list tile test.) Tj T*\n";
        }
        stream << "ET\n";

        // Accent bar varying by page index so visual scrolling is unmistakably clear
        const float r = 0.2f + 0.6f * ((i * 37) % 100) / 100.0f;
        const float g = 0.3f + 0.5f * ((i * 53) % 100) / 100.0f;
        const float b = 0.7f;
        stream << r << " " << g << " " << b << " rg 48 64 516 14 re f\n";

        const std::string content = stream.str();

        beginObj(pageObj);
        writeStr("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
                 "/Resources << /Font << /F1 3 0 R >> >> /Contents " +
                 std::to_string(contentObj) + " 0 R >>\nendobj\n");

        beginObj(contentObj);
        writeStr("<< /Length " + std::to_string(content.size()) + " >>\nstream\n");
        writeStr(content);
        writeStr("endstream\nendobj\n");
    }

    const size_t xrefPos = static_cast<size_t>(out.tellp());
    writeStr("xref\n0 " + std::to_string(offsets.size()) + "\n");
    writeStr("0000000000 65535 f \n");
    for (size_t i = 1; i < offsets.size(); ++i)
    {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%010zu 00000 n \n", offsets[i]);
        writeStr(buf);
    }

    writeStr("trailer\n<< /Size " + std::to_string(offsets.size()) + " /Root 1 0 R >>\n");
    writeStr("startxref\n" + std::to_string(xrefPos) + "\n%%EOF\n");
    return true;
}

int BenchmarkPdf(const std::filesystem::path& pdfPath)
{
    using clock = std::chrono::steady_clock;

    brink::MuPdfEngine engine;
    std::string err;

    const auto t0 = clock::now();
    if (!engine.Open(pdfPath.wstring(), err))
    {
        std::cerr << "[FAIL] " << pdfPath.filename().string() << ": " << err << "\n";
        return 1;
    }
    const auto tOpen = clock::now();

    const uint32_t pages = engine.PageCount();
    brink::PixelBuffer pix{};

    // Pass 1: Page 1 immediate low-res render
    const auto tP1Start = clock::now();
    bool p1Ok = (pages > 0) ? engine.RenderLowResPage(0, 512, pix) : true;
    const auto tP1End = clock::now();

    // Pass 2: Render 512x512 tiles across up to 60 sampled pages (cold display list)
    const uint32_t sampleCount = std::min(pages, 60u);
    const uint32_t step = (sampleCount > 0) ? std::max(1u, pages / sampleCount) : 1u;

    uint32_t tilesCold = 0;
    const auto tColdStart = clock::now();
    for (uint32_t p = 0; p < pages && tilesCold < sampleCount; p += step)
    {
        if (engine.RenderTile(p, 2.0f, 0, 0, 512, 512, pix))
        {
            ++tilesCold;
        }
    }
    const auto tColdEnd = clock::now();

    // Pass 2 warm: Re-render tiles from cached fz_display_list (simulates zoom settle)
    uint32_t tilesWarm = 0;
    const auto tWarmStart = clock::now();
    for (uint32_t p = 0; p < pages && tilesWarm < sampleCount; p += step)
    {
        if (engine.RenderTile(p, 2.5f, 256, 256, 512, 512, pix))
        {
            ++tilesWarm;
        }
    }
    const auto tWarmEnd = clock::now();

    const auto ms = [](auto a, auto b)
    {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };

    const double openMs = ms(t0, tOpen);
    const double page1Ms = ms(tP1Start, tP1End);
    const double coldAvgMs = tilesCold ? ms(tColdStart, tColdEnd) / tilesCold : 0.0;
    const double warmAvgMs = tilesWarm ? ms(tWarmStart, tWarmEnd) / tilesWarm : 0.0;
    const double cacheMb = static_cast<double>(engine.DisplayListCacheBytes()) / (1024.0 * 1024.0);

    std::printf(
        "[OK] %-32s | %4u pages | open %6.2f ms | p1 %5.2f ms (%s) | tile cold %5.2f ms | tile warm %5.2f ms | DL cache %5.1f MB | RSS %5.1f MB\n",
        pdfPath.filename().string().c_str(),
        pages,
        openMs,
        page1Ms,
        p1Ok ? "ok" : "err",
        coldAvgMs,
        warmAvgMs,
        cacheMb,
        WorkingSetMB());

    return 0;
}

#define CHECK_TRUE(cond, msg)                                                           \
    do                                                                                  \
    {                                                                                   \
        if (!(cond))                                                                    \
        {                                                                               \
            std::cerr << "[FAIL] " << __func__ << ": " << (msg) << "\n";                \
            return false;                                                               \
        }                                                                               \
    } while (0)

struct BgraPixel
{
    uint8_t b = 255;
    uint8_t g = 255;
    uint8_t r = 255;
    uint8_t a = 255;
};

BgraPixel SamplePixel(const brink::PixelBuffer& pix, int x, int y)
{
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= pix.width || static_cast<uint32_t>(y) >= pix.height)
    {
        return BgraPixel{};
    }
    const size_t off = static_cast<size_t>(y) * pix.stride + static_cast<size_t>(x) * 4;
    return BgraPixel{ pix.bgra[off + 0], pix.bgra[off + 1], pix.bgra[off + 2], pix.bgra[off + 3] };
}

// Generates a 3-page PDF specifically testing:
// - Page 0: Standard [0 0 612 792] with a crisp black bar at normalized (100..220, 190..210)
// - Page 1: Non-zero CropBox [72 72 540 720] inside MediaBox [0 0 612 792]
// - Page 2: 90-degree rotated page (/Rotate 90)
// Optionally injects a /Sig AcroForm field to test digital signature detection.
bool GenerateM2TestPdf(const std::filesystem::path& outPath, bool includeSignature)
{
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        return false;
    }

    std::vector<size_t> offsets;
    offsets.push_back(0);
    auto writeStr = [&](const std::string& s) { out.write(s.data(), static_cast<std::streamsize>(s.size())); };
    auto beginObj = [&](int objNum)
    {
        offsets.resize(std::max(offsets.size(), static_cast<size_t>(objNum + 1)), 0);
        offsets[objNum] = static_cast<size_t>(out.tellp());
        writeStr(std::to_string(objNum) + " 0 obj\n");
    };

    writeStr("%PDF-1.5\n%\xE2\xE3\xCF\xD3\n");

    // 1: Catalog
    beginObj(1);
    if (includeSignature)
    {
        writeStr("<< /Type /Catalog /Pages 2 0 R /AcroForm 9 0 R >>\nendobj\n");
    }
    else
    {
        writeStr("<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    }

    // 2: Pages
    beginObj(2);
    writeStr("<< /Type /Pages /Count 3 /Kids [3 0 R 5 0 R 7 0 R] >>\nendobj\n");

    // Page 0: Standard [0 0 612 792], black bar at normalized y=[190..210] => PDF y=[582..602]
    const std::string p0Stream = "0 0 0 rg 100 582 120 20 re f\n";
    beginObj(3);
    writeStr("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R >>\nendobj\n");
    beginObj(4);
    writeStr("<< /Length " + std::to_string(p0Stream.size()) + " >>\nstream\n" + p0Stream + "endstream\nendobj\n");

    // Page 1: Non-zero CropBox [72 72 540 720] (visible 468 x 648)
    const std::string p1Stream = "0.9 0.9 0.9 rg 72 72 468 648 re S\n";
    beginObj(5);
    writeStr("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /CropBox [72 72 540 720] /Contents 6 0 R >>\nendobj\n");
    beginObj(6);
    writeStr("<< /Length " + std::to_string(p1Stream.size()) + " >>\nstream\n" + p1Stream + "endstream\nendobj\n");

    // Page 2: 90-degree rotated page (/Rotate 90, visible 792 x 612)
    const std::string p2Stream = "0.95 0.95 0.95 rg 0 0 612 792 re f\n";
    beginObj(7);
    writeStr("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Rotate 90 /Contents 8 0 R >>\nendobj\n");
    beginObj(8);
    writeStr("<< /Length " + std::to_string(p2Stream.size()) + " >>\nstream\n" + p2Stream + "endstream\nendobj\n");

    if (includeSignature)
    {
        beginObj(9);
        writeStr("<< /SigFlags 3 /Fields [10 0 R] >>\nendobj\n");
        beginObj(10);
        writeStr("<< /FT /Sig /T (Signature1) /V << /Type /Sig /SubFilter /adbe.pkcs7.detached >> >>\nendobj\n");
    }

    const size_t xrefPos = static_cast<size_t>(out.tellp());
    writeStr("xref\n0 " + std::to_string(offsets.size()) + "\n");
    writeStr("0000000000 65535 f \n");
    for (size_t i = 1; i < offsets.size(); ++i)
    {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%010zu 00000 n \n", offsets[i]);
        writeStr(buf);
    }
    writeStr("trailer\n<< /Size " + std::to_string(offsets.size()) + " /Root 1 0 R >>\n");
    writeStr("startxref\n" + std::to_string(xrefPos) + "\n%%EOF\n");
    return true;
}

bool TestStrokeSplitter()
{
    brink::InkStroke s{};
    s.id = 1;
    s.pageIndex = 0;
    s.kind = brink::InkStrokeKind::Pen;
    s.baseWidthPt = 4.0f;
    s.pressureSensitive = true;
    for (int i = 0; i <= 10; ++i)
    {
        s.points.push_back(brink::InkPoint{
            100.0f + i * 20.0f, // x: 100 -> 300
            200.0f,
            0.2f + 0.08f * i    // pressure: 0.2 -> 1.0
        });
    }
    s.RecomputeBounds();

    // Fast AABB rejection & exact capsule hit test
    CHECK_TRUE(!brink::HitTestStrokeCapsule(s, 50.0f, 50.0f, 80.0f, 80.0f, 5.0f), "Expected miss far away");
    CHECK_TRUE(!brink::HitTestStrokeCapsule(s, 200.0f, 220.0f, 200.0f, 240.0f, 5.0f), "Expected miss below stroke");
    CHECK_TRUE(brink::HitTestStrokeCapsule(s, 200.0f, 180.0f, 200.0f, 220.0f, 5.0f), "Expected hit crossing stroke");

    // Precision split right down the middle at x=200 with radius=15
    uint64_t nextId = 100;
    auto allocId = [&]() { return nextId++; };
    auto split = brink::SplitStrokeByEraser(s, 200.0f, 180.0f, 200.0f, 220.0f, 15.0f, allocId);
    CHECK_TRUE(split.modified, "Expected stroke to be modified");
    CHECK_TRUE(split.pieces.size() == 2, "Expected 2 split pieces");
    CHECK_TRUE(split.pieces[0].id != split.pieces[1].id, "Expected distinct IDs for pieces");
    CHECK_TRUE(split.pieces[0].points.front().xPt <= 100.1f, "Left piece should start at x=100");
    CHECK_TRUE(split.pieces[0].points.back().xPt < 186.0f && split.pieces[0].points.back().xPt > 180.0f,
        "Left piece should end cleanly at eraser boundary");
    CHECK_TRUE(split.pieces[1].points.front().xPt > 214.0f && split.pieces[1].points.front().xPt < 220.0f,
        "Right piece should start cleanly at eraser boundary");
    CHECK_TRUE(split.pieces[1].points.back().xPt >= 299.9f, "Right piece should end at x=300");

    // Erasing entire left piece should yield 0 pieces
    auto eraseAll = brink::SplitStrokeByEraser(split.pieces[0], 90.0f, 200.0f, 200.0f, 200.0f, 20.0f, allocId);
    CHECK_TRUE(eraseAll.modified && eraseAll.pieces.empty(), "Expected complete erasure of left piece");

    // Single-point dot stroke
    brink::InkStroke dot{};
    dot.id = 2;
    dot.baseWidthPt = 6.0f;
    dot.points.push_back(brink::InkPoint{ 50.0f, 50.0f, 0.5f });
    dot.RecomputeBounds();
    CHECK_TRUE(brink::HitTestStrokeCapsule(dot, 52.0f, 50.0f, 52.0f, 50.0f, 2.0f), "Expected dot hit");
    auto dotSplit = brink::SplitStrokeByEraser(dot, 50.0f, 50.0f, 50.0f, 50.0f, 5.0f, allocId);
    CHECK_TRUE(dotSplit.modified && dotSplit.pieces.empty(), "Expected dot erased");

    std::cout << "[PASS] TestStrokeSplitter\n";
    return true;
}

bool TestAnnotationStoreAndUndo()
{
    brink::AnnotationStore store;
    CHECK_TRUE(!store.IsDirty(), "New store must not be dirty");
    CHECK_TRUE(!store.CanUndo() && !store.CanRedo(), "Stacks must start empty");

    brink::InkStroke s1{};
    s1.pageIndex = 0;
    s1.baseWidthPt = 2.0f;
    s1.points = { { 10.0f, 10.0f, 0.5f }, { 110.0f, 10.0f, 0.5f } };
    const uint64_t id1 = store.AddStroke(s1);
    CHECK_TRUE(id1 != 0 && store.TotalStrokeCount() == 1 && store.IsDirty(), "AddStroke failed");

    brink::InkStroke s2 = s1;
    s2.points = { { 10.0f, 40.0f, 0.5f }, { 110.0f, 40.0f, 0.5f } };
    store.AddStroke(s2);
    CHECK_TRUE(store.TotalStrokeCount() == 2, "Expected 2 strokes");

    // Save snapshot -> dirty clears
    auto payload1 = store.BuildSavePayload();
    CHECK_TRUE(payload1.strokesToAdd.size() == 2 && payload1.annotNamesToDelete.empty(), "Expected 2 adds on first save");
    store.MarkSaved(payload1);
    CHECK_TRUE(!store.IsDirty(), "Store should be clean after MarkSaved");

    // Regression: eraser misses in empty space must NOT corrupt or empty existing strokes!
    store.BeginEraseGesture();
    CHECK_TRUE(!store.ApplyPrecisionErase(0, 300.0f, 300.0f, 300.0f, 300.0f, 10.0f), "Expected precision miss in empty space");
    CHECK_TRUE(!store.ApplyWholeStrokeErase(0, 300.0f, 300.0f, 300.0f, 300.0f, 10.0f), "Expected whole-stroke miss in empty space");
    CHECK_TRUE(!store.EndEraseGesture(), "Empty-space erase gesture should not create Undo entry");
    {
        const auto intact = store.GetPageStrokes(0);
        CHECK_TRUE(intact.size() == 2 && intact[0].points.size() == 2 && intact[1].points.size() == 2,
            "Untouched strokes must retain all points after empty-space eraser miss");
    }

    // Precision-erase gesture: swipe twice across stroke 1 in ONE gesture -> 1 Undo entry!
    store.BeginEraseGesture();
    CHECK_TRUE(store.ApplyPrecisionErase(0, 40.0f, 0.0f, 40.0f, 20.0f, 6.0f), "Expected first split");
    CHECK_TRUE(store.ApplyPrecisionErase(0, 80.0f, 0.0f, 80.0f, 20.0f, 6.0f), "Expected second split in same gesture");
    CHECK_TRUE(store.EndEraseGesture(), "Expected erase gesture to commit");
    CHECK_TRUE(store.IsDirty(), "Store should be dirty after erase");
    CHECK_TRUE(store.TotalStrokeCount() == 4, "Expected 3 pieces of s1 + untouched s2 = 4 strokes");

    // Delta payload should delete original s1 and add the 3 new pieces (leaving s2 untouched!)
    auto payload2 = store.BuildSavePayload();
    CHECK_TRUE(payload2.annotNamesToDelete.size() == 1, "Expected 1 deleted original stroke");
    CHECK_TRUE(payload2.strokesToAdd.size() == 3, "Expected 3 newly split pieces to add");

    // Single Undo should revert the entire multi-swipe precision erase gesture back to clean saved state!
    CHECK_TRUE(store.Undo(), "Undo erase gesture failed");
    CHECK_TRUE(store.TotalStrokeCount() == 2, "Expected 2 original strokes after Undo");
    CHECK_TRUE(!store.IsDirty(), "Undo back to saved depth should clear dirty flag");

    // Redo restores the 4 strokes and marks dirty again
    CHECK_TRUE(store.Redo(), "Redo erase gesture failed");
    CHECK_TRUE(store.TotalStrokeCount() == 4 && store.IsDirty(), "Redo failed");

    // Whole-stroke erase gesture across all pieces
    store.BeginEraseGesture();
    store.ApplyWholeStrokeErase(0, 0.0f, 10.0f, 120.0f, 10.0f, 5.0f);
    store.EndEraseGesture();
    CHECK_TRUE(store.TotalStrokeCount() == 1, "Whole-stroke erase should leave only s2");

    std::cout << "[PASS] TestAnnotationStoreAndUndo\n";
    return true;
}

bool TestMuPdfSignatureAndRoundTripSave()
{
    namespace fs = std::filesystem;
    const fs::path tempDir = fs::temp_directory_path() / "brink_m2_tests";
    fs::create_directories(tempDir);

    const fs::path signedPdf = tempDir / "signed_test.pdf";
    const fs::path workPdf = tempDir / "roundtrip_test.pdf";
    const fs::path copyPdf = tempDir / "roundtrip_copy.pdf";
    fs::remove(signedPdf);
    fs::remove(workPdf);
    fs::remove(copyPdf);

    CHECK_TRUE(GenerateM2TestPdf(signedPdf, true), "Failed to write signed PDF");
    CHECK_TRUE(GenerateM2TestPdf(workPdf, false), "Failed to write unsigned round-trip PDF");

    // 1. Verify /Sig digital signature detection
    {
        brink::MuPdfEngine sigEngine;
        std::string err;
        CHECK_TRUE(sigEngine.Open(signedPdf.wstring(), err), "Failed to open signed PDF: " + err);
        CHECK_TRUE(sigEngine.HasDigitalSignatures(), "Expected HasDigitalSignatures() == true for /Sig PDF");
    }

    brink::MuPdfEngine engine;
    std::string err;
    CHECK_TRUE(engine.Open(workPdf.wstring(), err), "Failed to open round-trip PDF: " + err);
    CHECK_TRUE(!engine.HasDigitalSignatures(), "Expected HasDigitalSignatures() == false for unsigned PDF");
    CHECK_TRUE(engine.PageCount() == 3, "Expected 3 pages");

    const auto p1Size = engine.GetPageSize(1);
    CHECK_TRUE(std::abs(p1Size.widthPt - 468.0f) < 1.0f && std::abs(p1Size.heightPt - 648.0f) < 1.0f,
        "Expected CropBox page 1 size 468x648");

    // 2. Build test strokes across all 3 pages
    brink::AnnotationStore store;

    // Stroke A (Page 0): Variable-width crimson Pen stroke at y=100, x=80..320 (pressure 0.0 -> 1.0)
    brink::InkStroke penStroke{};
    penStroke.pageIndex = 0;
    penStroke.kind = brink::InkStrokeKind::Pen;
    penStroke.color = { 0.85f, 0.10f, 0.10f, 1.0f };
    penStroke.baseWidthPt = 10.0f;
    penStroke.pressureSensitive = true;
    for (int i = 0; i <= 12; ++i)
    {
        penStroke.points.push_back(brink::InkPoint{
            80.0f + i * 20.0f,
            100.0f,
            static_cast<float>(i) / 12.0f
        });
    }
    const uint64_t penId = store.AddStroke(penStroke);

    // Stroke B (Page 0): Yellow /BM /Multiply Highlighter across the black bar at (100..220, 190..210)
    // Drawn horizontally across y=200 from x=60..280 (covers white paper at x=75 AND black bar at x=160)
    brink::InkStroke hlStroke{};
    hlStroke.pageIndex = 0;
    hlStroke.kind = brink::InkStrokeKind::Highlighter;
    hlStroke.color = { 1.0f, 0.92f, 0.20f, 0.55f };
    hlStroke.baseWidthPt = 28.0f;
    hlStroke.pressureSensitive = false;
    hlStroke.points = { { 60.0f, 200.0f, 0.5f }, { 280.0f, 200.0f, 0.5f } };
    store.AddStroke(hlStroke);

    // Stroke C (Page 1, non-zero CropBox [72 72 540 720]): Blue Pen stroke at normalized (100, 150) -> (340, 150)
    brink::InkStroke cropStroke{};
    cropStroke.pageIndex = 1;
    cropStroke.kind = brink::InkStrokeKind::Pen;
    cropStroke.color = { 0.05f, 0.25f, 0.95f, 1.0f };
    cropStroke.baseWidthPt = 12.0f;
    cropStroke.pressureSensitive = false;
    cropStroke.points = { { 100.0f, 150.0f, 0.5f }, { 340.0f, 150.0f, 0.5f } };
    store.AddStroke(cropStroke);

    // Stroke D (Page 2, /Rotate 90): Green Pen stroke at normalized (150, 120) -> (450, 120)
    brink::InkStroke rotStroke{};
    rotStroke.pageIndex = 2;
    rotStroke.kind = brink::InkStrokeKind::Pen;
    rotStroke.color = { 0.05f, 0.70f, 0.20f, 1.0f };
    rotStroke.baseWidthPt = 12.0f;
    rotStroke.pressureSensitive = false;
    rotStroke.points = { { 150.0f, 120.0f, 0.5f }, { 450.0f, 120.0f, 0.5f } };
    store.AddStroke(rotStroke);

    // 3. Save atomically in-place
    brink::SaveRequest req{};
    req.targetPath = workPdf.wstring();
    req.saveAsCopy = false;
    req.payload = store.BuildSavePayload();

    brink::SaveResult saveRes{};
    CHECK_TRUE(engine.SaveWithAnnotations(req, saveRes), "SaveWithAnnotations failed: " + saveRes.error);
    CHECK_TRUE(saveRes.success && saveRes.incremental, "Expected successful incremental save");
    CHECK_TRUE(!fs::exists(workPdf.wstring() + L".tmp"), "Temporary .tmp file must not remain after atomic swap");
    store.MarkSaved(req.payload);

    // 4. Reload fresh in an independent MuPdfEngine (simulating Edge / Acrobat / fresh open) and verify pixels!
    {
        brink::MuPdfEngine verify;
        std::string vErr;
        CHECK_TRUE(verify.Open(workPdf.wstring(), vErr), "Failed to reopen saved PDF: " + vErr);

        const float scale = 2.0f;
        brink::PixelBuffer p0{};
        CHECK_TRUE(verify.RenderTile(0, scale, 0, 0, 800, 600, p0), "Failed to render saved Page 0");

        // (a) Variable-width crimson pen at y=100: check thin end (x=90) vs thick end (x=310)
        const auto penMidPx = SamplePixel(p0, 400, 200); // (200, 100) * 2
        CHECK_TRUE(penMidPx.r > 180 && penMidPx.g < 60 && penMidPx.b < 60,
            "Expected crimson pen ink at (200, 100) on Page 0");

        // Measure vertical stroke thickness in pixels at x=90 (low pressure) vs x=310 (high pressure)
        auto measureCrimsonHeight = [&](int pxX) -> int
        {
            int count = 0;
            for (int y = 170; y <= 230; ++y)
            {
                const auto px = SamplePixel(p0, pxX, y);
                if (px.r > 160 && px.g < 100 && px.b < 100)
                {
                    ++count;
                }
            }
            return count;
        };
        const int thinH = measureCrimsonHeight(180);  // x=90 pt
        const int thickH = measureCrimsonHeight(620); // x=310 pt
        CHECK_TRUE(thinH >= 5 && thickH > thinH + 6,
            "Expected variable-width /AP outline to render thicker at high pressure (thin=" +
            std::to_string(thinH) + "px, thick=" + std::to_string(thickH) + "px)");

        // (b) Yellow /BM /Multiply highlighter on white paper (x=75, y=200 => px 150, 400)
        const auto hlWhitePx = SamplePixel(p0, 150, 400);
        CHECK_TRUE(hlWhitePx.r > 240 && hlWhitePx.g > 230 && hlWhitePx.b < 190,
            "Expected warm yellow multiply highlighter over white paper");

        // (c) Yellow /BM /Multiply highlighter over black bar (x=160, y=200 => px 320, 400): MUST stay jet black!
        const auto hlBlackPx = SamplePixel(p0, 320, 400);
        CHECK_TRUE(hlBlackPx.r < 25 && hlBlackPx.g < 25 && hlBlackPx.b < 25,
            "Expected black text/bar under /BM /Multiply highlighter to remain jet black");

        // (d) Page 1 (Non-zero CropBox [72 72 540 720]): Blue pen at normalized (220, 150) => px (440, 300)
        brink::PixelBuffer p1{};
        CHECK_TRUE(verify.RenderTile(1, scale, 0, 0, 800, 600, p1), "Failed to render saved Page 1 (CropBox)");
        const auto cropBluePx = SamplePixel(p1, 440, 300);
        const auto cropOutsidePx = SamplePixel(p1, 440, 100);
        CHECK_TRUE(cropBluePx.b > 190 && cropBluePx.r < 60,
            "Expected blue pen stroke aligned accurately on non-zero CropBox page");
        CHECK_TRUE(cropOutsidePx.r > 240 && cropOutsidePx.g > 240 && cropOutsidePx.b > 240,
            "Expected white background away from stroke on CropBox page");

        // (e) Page 2 (/Rotate 90): Green pen at normalized (300, 120) => px (600, 240)
        brink::PixelBuffer p2{};
        CHECK_TRUE(verify.RenderTile(2, scale, 0, 0, 900, 600, p2), "Failed to render saved Page 2 (Rotated)");
        const auto rotGreenPx = SamplePixel(p2, 600, 240);
        CHECK_TRUE(rotGreenPx.g > 140 && rotGreenPx.r < 70 && rotGreenPx.b < 90,
            "Expected green pen stroke aligned accurately on 90-degree rotated page");
    }

    // 5. Test incremental delete + re-save (erase Stroke A on Page 0, save again, verify gone!)
    (void)penId;
    store.BeginEraseGesture();
    CHECK_TRUE(store.ApplyWholeStrokeErase(0, 200.0f, 100.0f, 200.0f, 100.0f, 10.0f), "Expected to erase pen stroke");
    store.EndEraseGesture();

    brink::SaveRequest delReq{};
    delReq.targetPath = workPdf.wstring();
    delReq.saveAsCopy = false;
    delReq.payload = store.BuildSavePayload();
    CHECK_TRUE(delReq.payload.annotNamesToDelete.size() == 1, "Expected 1 annotation deletion in delta");

    brink::SaveResult delRes{};
    CHECK_TRUE(engine.SaveWithAnnotations(delReq, delRes), "Second incremental save failed: " + delRes.error);
    store.MarkSaved(delReq.payload);

    {
        brink::MuPdfEngine verify2;
        std::string vErr;
        CHECK_TRUE(verify2.Open(workPdf.wstring(), vErr), "Failed to reopen after delete save");
        brink::PixelBuffer p0{};
        CHECK_TRUE(verify2.RenderTile(0, 2.0f, 0, 0, 800, 600, p0), "Failed to render Page 0 after delete");
        const auto clearedPx = SamplePixel(p0, 400, 200);
        CHECK_TRUE(clearedPx.r > 240 && clearedPx.g > 240 && clearedPx.b > 240,
            "Expected erased pen stroke to be deleted from PDF");
        const auto keptHlPx = SamplePixel(p0, 150, 400);
        CHECK_TRUE(keptHlPx.r > 240 && keptHlPx.g > 230 && keptHlPx.b < 190,
            "Expected surviving highlighter annotation to remain intact");
    }

    // 6. Test Save a Copy leaves original untouched and creates valid copy
    brink::SaveRequest copyReq{};
    copyReq.targetPath = copyPdf.wstring();
    copyReq.saveAsCopy = true;
    copyReq.payload = store.BuildSavePayload();
    brink::SaveResult copyRes{};
    CHECK_TRUE(engine.SaveWithAnnotations(copyReq, copyRes), "Save a Copy failed: " + copyRes.error);
    CHECK_TRUE(fs::exists(copyPdf), "Copy PDF file must exist");

    engine.Close();
    fs::remove(signedPdf);
    fs::remove(workPdf);
    fs::remove(copyPdf);
    std::error_code ec;
    fs::remove(tempDir, ec);

    std::cout << "[PASS] TestMuPdfSignatureAndRoundTripSave\n";
    return true;
}

int RunMilestone2Tests()
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    bool ok = true;
    ok = TestStrokeSplitter() && ok;
    ok = TestAnnotationStoreAndUndo() && ok;
    ok = TestMuPdfSignatureAndRoundTripSave() && ok;
    if (ok)
    {
        std::cout << "ALL MILESTONE 2 TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "ONE OR MORE MILESTONE 2 TESTS FAILED.\n";
    return 1;
}

bool TestPageLayoutSpread()
{
    std::vector<brink::PageSize> sizes = {
        { 612.0f, 792.0f },
        { 612.0f, 792.0f },
        { 612.0f, 792.0f },
        { 612.0f, 792.0f },
        { 612.0f, 792.0f }
    };

    const auto cont = brink::PageLayoutCalculator::Compute(sizes, brink::ReadingLayoutMode::Continuous, true);
    if (cont.pages.size() != 5 || cont.rowCount != 5)
    {
        std::cerr << "[FAIL] Continuous layout count mismatch\n";
        return false;
    }
    if (!(cont.pages[1].yPt > cont.pages[0].yPt + cont.pages[0].heightPt))
    {
        std::cerr << "[FAIL] Continuous pages overlap vertically\n";
        return false;
    }

    const auto spreadCover = brink::PageLayoutCalculator::Compute(sizes, brink::ReadingLayoutMode::TwoPageSpread, true);
    if (spreadCover.rowCount != 3 ||
        spreadCover.pages[0].spreadRow != 0 ||
        spreadCover.pages[1].spreadRow != 1 ||
        spreadCover.pages[2].spreadRow != 1 ||
        !(spreadCover.pages[2].xPt > spreadCover.pages[1].xPt + spreadCover.pages[1].widthPt))
    {
        std::cerr << "[FAIL] TwoPageSpread with cover offset geometry invalid\n";
        return false;
    }

    const auto spreadNoCover = brink::PageLayoutCalculator::Compute(sizes, brink::ReadingLayoutMode::TwoPageSpread, false);
    if (spreadNoCover.rowCount != 3 ||
        spreadNoCover.pages[0].spreadRow != 0 ||
        spreadNoCover.pages[1].spreadRow != 0 ||
        spreadNoCover.pages[4].spreadRow != 2)
    {
        std::cerr << "[FAIL] TwoPageSpread without cover offset geometry invalid\n";
        return false;
    }

    std::cout << "[PASS] TestPageLayoutSpread\n";
    return true;
}

bool TestAppStatePersistence()
{
    namespace fs = std::filesystem;
    const fs::path tempPath = fs::temp_directory_path() / L"brink_test_state.json";
    std::error_code ec;
    fs::remove(tempPath, ec);

    brink::PersistedAppState out{};
    out.window = { true, 120, 80, 1440, 900, false };
    out.toolPresets.penColor = { 0.8f, 0.1f, 0.2f, 1.0f };
    out.toolPresets.penWidthPt = 3.5f;
    out.toolPresets.pressureSensitive = false;
    out.toolPresets.highlighterMode = brink::HighlighterMode::Freehand;
    out.defaultLayout = brink::ReadingLayoutMode::TwoPageSpread;
    out.defaultTwoPageCoverOffset = false;
    brink::AppStateStore::RecordFileOpened(out, L"C:\\Docs\\Alpha.pdf");
    brink::AppStateStore::RecordFileOpened(out, L"C:\\Docs\\Beta.pdf");
    brink::AppStateStore::UpdateFileState(out, L"C:\\Docs\\Alpha.pdf", { 7, 1.75f, brink::ReadingLayoutMode::SinglePageFit, true });

    if (!brink::AppStateStore::Save(tempPath.wstring(), out))
    {
        std::cerr << "[FAIL] AppStateStore::Save failed\n";
        return false;
    }

    brink::PersistedAppState loaded{};
    if (!brink::AppStateStore::Load(tempPath.wstring(), loaded))
    {
        std::cerr << "[FAIL] AppStateStore::Load failed\n";
        fs::remove(tempPath, ec);
        return false;
    }

    brink::FileReadingState alpha{};
    const bool ok =
        loaded.window.valid &&
        loaded.window.width == 1440 &&
        loaded.window.height == 900 &&
        std::abs(loaded.toolPresets.penWidthPt - 3.5f) < 0.01f &&
        !loaded.toolPresets.pressureSensitive &&
        loaded.toolPresets.highlighterMode == brink::HighlighterMode::Freehand &&
        loaded.defaultLayout == brink::ReadingLayoutMode::TwoPageSpread &&
        !loaded.defaultTwoPageCoverOffset &&
        loaded.recentFiles.size() == 2 &&
        loaded.recentFiles[0] == L"C:\\Docs\\Beta.pdf" &&
        brink::AppStateStore::TryGetFileState(loaded, L"c:/docs/alpha.pdf", alpha) &&
        alpha.lastPage == 7 &&
        std::abs(alpha.zoom - 1.75f) < 0.01f &&
        alpha.layout == brink::ReadingLayoutMode::SinglePageFit;

    fs::remove(tempPath, ec);
    if (!ok)
    {
        std::cerr << "[FAIL] AppStateStore round-trip values mismatch\n";
        return false;
    }
    std::cout << "[PASS] TestAppStatePersistence\n";
    return true;
}

bool TestMilestone3TextAndMarkupRoundTrip()
{
    namespace fs = std::filesystem;
    const fs::path tempDir = fs::temp_directory_path() / L"brink_m3_tests";
    std::error_code ec;
    fs::remove_all(tempDir, ec);
    fs::create_directories(tempDir, ec);
    const fs::path pdfPath = tempDir / L"reader_m3.pdf";

    if (!GenerateSyntheticPdf(pdfPath, 3))
    {
        std::cerr << "[FAIL] Failed to generate M3 test PDF\n";
        return false;
    }

    brink::MuPdfEngine engine;
    std::string err;
    if (!engine.Open(pdfPath.wstring(), err))
    {
        std::cerr << "[FAIL] MuPdfEngine::Open failed: " << err << "\n";
        return false;
    }

    brink::PageTextData pageText{};
    if (!engine.ExtractPageText(0, pageText) || pageText.Empty())
    {
        std::cerr << "[FAIL] ExtractPageText returned empty on page 0\n";
        return false;
    }

    std::vector<brink::SearchMatch> matches;
    if (!engine.SearchPageText(0, "Page 1", matches) || matches.empty())
    {
        std::cerr << "[FAIL] SearchPageText failed to find 'Page 1' on page 0\n";
        return false;
    }

    brink::AnnotationStore store;
    brink::HighlightAnnot hl{};
    hl.pageIndex = 0;
    hl.quads = matches[0].quads;
    hl.selectedText = "Page 1";
    hl.color = { 1.0f, 0.91f, 0.22f, 0.45f };
    store.AddHighlight(hl);

    brink::FreeTextAnnot ft{};
    ft.pageIndex = 0;
    ft.rect = { 80.0f, 180.0f, 280.0f, 230.0f };
    ft.text = "Milestone 3 FreeText (verified)";
    ft.fontSizePt = 12.0f;
    store.AddFreeText(ft);

    brink::StickyNoteAnnot note{};
    note.pageIndex = 0;
    note.xPt = 320.0f;
    note.yPt = 180.0f;
    note.text = "Review this section later";
    store.AddStickyNote(note);

    if (store.GetAllMarkupSummaries().size() != 3)
    {
        std::cerr << "[FAIL] Expected 3 markup summaries\n";
        return false;
    }

    store.Undo();
    if (store.TotalMarkupCount() != 2)
    {
        std::cerr << "[FAIL] Undo sticky note failed\n";
        return false;
    }
    store.Redo();
    if (store.TotalMarkupCount() != 3)
    {
        std::cerr << "[FAIL] Redo sticky note failed\n";
        return false;
    }

    brink::SaveRequest req{};
    req.targetPath = pdfPath.wstring();
    req.saveAsCopy = false;
    req.payload = store.BuildSavePayload();
    brink::SaveResult res{};
    if (!engine.SaveWithAnnotations(req, res) || !res.success)
    {
        std::cerr << "[FAIL] M3 SaveWithAnnotations failed: " << res.error << "\n";
        return false;
    }
    store.MarkSaved(req.payload);
    engine.Close();

    fz_context* ctx = fz_new_context(nullptr, nullptr, 16 * 1024 * 1024);
    fz_register_document_handlers(ctx);
    bool foundHl = false, foundFt = false, foundNote = false;
    fz_try(ctx)
    {
        std::string utf8Path;
        int n = WideCharToMultiByte(CP_UTF8, 0, pdfPath.wstring().c_str(), -1, nullptr, 0, nullptr, nullptr);
        utf8Path.resize(static_cast<size_t>(n > 0 ? n - 1 : 0));
        WideCharToMultiByte(CP_UTF8, 0, pdfPath.wstring().c_str(), -1, utf8Path.data(), n, nullptr, nullptr);

        fz_document* doc = fz_open_document(ctx, utf8Path.c_str());
        pdf_document* pdf = pdf_specifics(ctx, doc);
        pdf_page* p = pdf_load_page(ctx, pdf, 0);
        for (pdf_annot* a = pdf_first_annot(ctx, p); a != nullptr; a = pdf_next_annot(ctx, a))
        {
            const auto t = pdf_annot_type(ctx, a);
            pdf_obj* obj = pdf_annot_obj(ctx, a);
            if (t == PDF_ANNOT_HIGHLIGHT && pdf_dict_get(ctx, obj, PDF_NAME(QuadPoints)) && pdf_dict_get(ctx, obj, PDF_NAME(AP)))
            {
                foundHl = true;
            }
            if (t == PDF_ANNOT_FREE_TEXT && pdf_dict_get(ctx, obj, PDF_NAME(DA)) && pdf_dict_get(ctx, obj, PDF_NAME(AP)))
            {
                const char* c = pdf_annot_contents(ctx, a);
                if (c && std::string(c).find("Milestone 3 FreeText") != std::string::npos)
                {
                    foundFt = true;
                }
            }
            if (t == PDF_ANNOT_TEXT)
            {
                const char* c = pdf_annot_contents(ctx, a);
                if (c && std::string(c).find("Review this section") != std::string::npos)
                {
                    foundNote = true;
                }
            }
        }
        pdf_drop_page(ctx, p);
        fz_drop_document(ctx, doc);
    }
    fz_catch(ctx)
    {
        std::cerr << "[FAIL] Exception verifying M3 saved PDF: " << fz_caught_message(ctx) << "\n";
    }
    fz_drop_context(ctx);

    fs::remove_all(tempDir, ec);

    if (!foundHl || !foundFt || !foundNote)
    {
        std::cerr << "[FAIL] Missing saved M3 annotations (hl=" << foundHl
                  << ", ft=" << foundFt << ", note=" << foundNote << ")\n";
        return false;
    }

    std::cout << "[PASS] TestMilestone3TextAndMarkupRoundTrip\n";
    return true;
}

int RunMilestone3Tests()
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    bool ok = true;
    ok = TestPageLayoutSpread() && ok;
    ok = TestAppStatePersistence() && ok;
    ok = TestMilestone3TextAndMarkupRoundTrip() && ok;
    if (ok)
    {
        std::cout << "ALL MILESTONE 3 TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "ONE OR MORE MILESTONE 3 TESTS FAILED.\n";
    return 1;
}

// =========================================================================
// Milestone 4 Tests: Page Ops, Annotation Remapping, AcroForms & Resilience
// =========================================================================

bool GenerateAcroFormPdf(const std::filesystem::path& outPath)
{
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) return false;

    std::vector<size_t> offsets(1, 0);
    auto writeStr = [&](const std::string& s) { out.write(s.data(), static_cast<std::streamsize>(s.size())); };
    auto beginObj = [&](int objNum)
    {
        offsets.resize(std::max(offsets.size(), static_cast<size_t>(objNum + 1)), 0);
        offsets[objNum] = static_cast<size_t>(out.tellp());
        writeStr(std::to_string(objNum) + " 0 obj\n");
    };

    writeStr("%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");

    // 1: Catalog, 2: Pages, 3: Helvetica Font, 4: Page 1, 5: Content stream
    // 6: Text field widget, 7: Checkbox widget, 8: Radio parent, 9: Radio opt A, 10: Radio opt B, 11: ComboBox widget
    // 12: Checkbox AP Off, 13: Checkbox AP Yes
    beginObj(1);
    writeStr("<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [6 0 R 7 0 R 8 0 R 11 0 R] /NeedAppearances true /DA (/Helv 12 Tf 0 g) /DR << /Font << /Helv 3 0 R >> >> >> >>\nendobj\n");

    beginObj(2);
    writeStr("<< /Type /Pages /Count 1 /Kids [4 0 R] >>\nendobj\n");

    beginObj(3);
    writeStr("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>\nendobj\n");

    const std::string content =
        "0.1 0.1 0.15 rg BT /F1 16 Tf 50 740 Td (brink AcroForm Test) Tj ET\n"
        "BT /F1 11 Tf 50 690 Td (Full Name:) Tj ET\n"
        "BT /F1 11 Tf 50 640 Td (Subscribe:) Tj ET\n"
        "BT /F1 11 Tf 50 590 Td (Plan:  [A] Basic   [B] Pro) Tj ET\n"
        "BT /F1 11 Tf 50 540 Td (Country:) Tj ET\n";

    beginObj(4);
    writeStr("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R >> >> /Contents 5 0 R /Annots [6 0 R 7 0 R 9 0 R 10 0 R 11 0 R] >>\nendobj\n");

    beginObj(5);
    writeStr("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "endstream\nendobj\n");

    // 6: Text field
    beginObj(6);
    writeStr("<< /Type /Annot /Subtype /Widget /FT /Tx /T (full_name) /V () /Rect [140 680 380 706] /DA (/Helv 12 Tf 0 g) /F 4 /P 4 0 R >>\nendobj\n");

    // 7: Checkbox
    const std::string apOff = "q 0.3 G 1 w 0.5 0.5 17 17 re S Q\n";
    const std::string apYes = "q 0.3 G 1 w 0.5 0.5 17 17 re S 0 0.45 0.85 RG 2 w 3 9 m 7 4 l 15 14 l S Q\n";
    beginObj(7);
    writeStr("<< /Type /Annot /Subtype /Widget /FT /Btn /T (subscribe) /V /Off /AS /Off /Rect [140 632 158 650] /AP << /N << /Off 12 0 R /Yes 13 0 R >> >> /F 4 /P 4 0 R >>\nendobj\n");

    // 8: Radio group parent
    beginObj(8);
    writeStr("<< /FT /Btn /Ff 49152 /T (plan) /V /Off /Kids [9 0 R 10 0 R] >>\nendobj\n");

    // 9: Radio A
    beginObj(9);
    writeStr("<< /Type /Annot /Subtype /Widget /Parent 8 0 R /AS /Off /Rect [140 584 158 602] /AP << /N << /Off 12 0 R /Basic 13 0 R >> >> /F 4 /P 4 0 R >>\nendobj\n");

    // 10: Radio B
    beginObj(10);
    writeStr("<< /Type /Annot /Subtype /Widget /Parent 8 0 R /AS /Off /Rect [220 584 238 602] /AP << /N << /Off 12 0 R /Pro 13 0 R >> >> /F 4 /P 4 0 R >>\nendobj\n");

    // 11: ComboBox (Ff = 131072 = Combo)
    beginObj(11);
    writeStr("<< /Type /Annot /Subtype /Widget /FT /Ch /Ff 131072 /T (country) /Opt [(Turkey) (Germany) (Japan)] /V (Turkey) /Rect [140 530 320 556] /DA (/Helv 12 Tf 0 g) /F 4 /P 4 0 R >>\nendobj\n");

    beginObj(12);
    writeStr("<< /Type /XObject /Subtype /Form /BBox [0 0 18 18] /Length " + std::to_string(apOff.size()) + " >>\nstream\n" + apOff + "endstream\nendobj\n");

    beginObj(13);
    writeStr("<< /Type /XObject /Subtype /Form /BBox [0 0 18 18] /Length " + std::to_string(apYes.size()) + " >>\nstream\n" + apYes + "endstream\nendobj\n");

    const size_t xrefPos = static_cast<size_t>(out.tellp());
    writeStr("xref\n0 " + std::to_string(offsets.size()) + "\n");
    writeStr("0000000000 65535 f \n");
    for (size_t i = 1; i < offsets.size(); ++i)
    {
        char entry[32]{};
        std::snprintf(entry, sizeof(entry), "%010zu 00000 n \n", offsets[i]);
        writeStr(entry);
    }
    writeStr("trailer\n<< /Size " + std::to_string(offsets.size()) + " /Root 1 0 R >>\nstartxref\n" + std::to_string(xrefPos) + "\n%%EOF\n");
    return true;
}

bool TestPageOpsAndRemapping()
{
    std::cout << "[M4] TestPageOpsAndRemapping... ";
    const auto dir = std::filesystem::temp_directory_path() / "brink_m4_tests";
    std::filesystem::create_directories(dir);
    const auto mainPdf = dir / "main_4p.pdf";
    const auto mergePdf = dir / "merge_2p.pdf";
    const auto extractPdf = dir / "extracted.pdf";

    if (!GenerateSyntheticPdf(mainPdf, 4) || !GenerateSyntheticPdf(mergePdf, 2))
    {
        std::cerr << "FAIL: synthetic PDF generation\n";
        return false;
    }

    brink::MuPdfEngine engine;
    std::string err;
    if (!engine.Open(mainPdf.wstring(), err) || engine.PageCount() != 4)
    {
        std::cerr << "FAIL: open mainPdf (" << err << ")\n";
        return false;
    }

    brink::AnnotationStore store;
    brink::InkStroke s0{};
    s0.pageIndex = 0;
    s0.color = { 0.9f, 0.1f, 0.1f, 1.0f };
    s0.baseWidthPt = 3.0f;
    s0.points = { { 100.0f, 100.0f, 0.5f }, { 200.0f, 120.0f, 0.6f } };
    const uint64_t id0 = store.AddStroke(s0);

    brink::FreeTextAnnot ft{};
    ft.pageIndex = 1;
    ft.rect = { 50.0f, 60.0f, 200.0f, 96.0f };
    ft.text = "Keep me on moved page";
    const uint64_t ftId = store.AddFreeText(ft);

    // 1. Reorder: [2, 0, 3, 1] => old page 0 moves to new page 1; old page 1 moves to new page 3.
    std::vector<uint32_t> order = { 2, 0, 3, 1 };
    if (!engine.ReorderPages(order, err))
    {
        std::cerr << "FAIL: ReorderPages (" << err << ")\n";
        return false;
    }
    store.RemapPages(order);
    if (store.GetPageStrokes(1).size() != 1 || store.GetPageStrokes(1)[0].id != id0 ||
        store.GetPageFreeTexts(3).size() != 1 || store.GetPageFreeTexts(3)[0].id != ftId)
    {
        std::cerr << "FAIL: annotation remap after ReorderPages\n";
        return false;
    }

    // 2. Rotate page 1 (which is 612x792) by +90 CW => becomes 792x612.
    const auto oldPs = engine.GetPageSize(1);
    if (!engine.RotatePages({ 1 }, 90, err))
    {
        std::cerr << "FAIL: RotatePages (" << err << ")\n";
        return false;
    }
    store.RotatePageAnnotations(1, 90, oldPs.widthPt, oldPs.heightPt);
    const auto newPs = engine.GetPageSize(1);
    if (std::abs(newPs.widthPt - 792.0f) > 1.0f || std::abs(newPs.heightPt - 612.0f) > 1.0f)
    {
        std::cerr << "FAIL: rotated page dimensions " << newPs.widthPt << "x" << newPs.heightPt << "\n";
        return false;
    }
    const auto rotStrokes = store.GetPageStrokes(1);
    if (rotStrokes.empty() || std::abs(rotStrokes[0].points[0].xPt - (oldPs.heightPt - 100.0f)) > 0.5f ||
        std::abs(rotStrokes[0].points[0].yPt - 100.0f) > 0.5f)
    {
        std::cerr << "FAIL: rotated stroke coords\n";
        return false;
    }

    // 3. Merge 2 pages at index 2 => total 6 pages; old page 3 (with ftId) shifts to page 5.
    uint32_t inserted = 0;
    if (!engine.MergePdf(mergePdf.wstring(), 2, inserted, err) || inserted != 2 || engine.PageCount() != 6)
    {
        std::cerr << "FAIL: MergePdf (" << err << ")\n";
        return false;
    }
    store.RemapPages({ 0, 1, brink::kInvalidPageIndex, brink::kInvalidPageIndex, 2, 3 });
    if (store.GetPageFreeTexts(5).size() != 1 || store.GetPageFreeTexts(5)[0].id != ftId)
    {
        std::cerr << "FAIL: annotation remap after MergePdf\n";
        return false;
    }

    // 4. Delete page 0 => total 5 pages; stroke on 1 moves to 0; ft on 5 moves to 4.
    if (!engine.DeletePages({ 0 }, err) || engine.PageCount() != 5)
    {
        std::cerr << "FAIL: DeletePages (" << err << ")\n";
        return false;
    }
    store.RemapPages({ 1, 2, 3, 4, 5 });
    if (store.GetPageStrokes(0).size() != 1 || store.GetPageFreeTexts(4).size() != 1)
    {
        std::cerr << "FAIL: annotation remap after DeletePages\n";
        return false;
    }

    // 5. Extract pages {0, 4} into a standalone 2-page PDF.
    if (!engine.ExtractPages({ 0, 4 }, extractPdf.wstring(), err))
    {
        std::cerr << "FAIL: ExtractPages (" << err << ")\n";
        return false;
    }
    {
        brink::MuPdfEngine extCheck;
        if (!extCheck.Open(extractPdf.wstring(), err) || extCheck.PageCount() != 2)
        {
            std::cerr << "FAIL: reopen extracted PDF\n";
            return false;
        }
        const auto extP0 = extCheck.GetPageSize(0);
        if (std::abs(extP0.widthPt - 792.0f) > 1.0f || std::abs(extP0.heightPt - 612.0f) > 1.0f)
        {
            std::cerr << "FAIL: extracted rotated page dims\n";
            return false;
        }
    }

    // 6. Save full modified main PDF atomically and reload cleanly.
    brink::SaveRequest req{};
    req.payload = store.BuildSavePayload();
    brink::SaveResult sres{};
    if (!engine.SaveWithAnnotations(req, sres) || !sres.success || sres.incremental)
    {
        std::cerr << "FAIL: SaveWithAnnotations after structural edits (ok=" << sres.success
                  << " inc=" << sres.incremental << " err=" << sres.error << ")\n";
        return false;
    }
    engine.Close();

    brink::MuPdfEngine reload;
    if (!reload.Open(mainPdf.wstring(), err) || reload.PageCount() != 5)
    {
        std::cerr << "FAIL: reload saved mainPdf\n";
        return false;
    }
    const auto reloadedP0 = reload.GetPageSize(0);
    if (std::abs(reloadedP0.widthPt - 792.0f) > 1.0f || std::abs(reloadedP0.heightPt - 612.0f) > 1.0f)
    {
        std::cerr << "FAIL: reloaded rotated page dims\n";
        return false;
    }
    std::string page4Text;
    brink::PageTextData p4Data{};
    if (!reload.ExtractPageText(4, p4Data) || p4Data.Empty())
    {
        std::cerr << "FAIL: text extract on reloaded page 4\n";
        return false;
    }

    std::cout << "PASS\n";
    return true;
}

bool TestAcroFormsRoundTrip()
{
    std::cout << "[M4] TestAcroFormsRoundTrip... ";
    const auto dir = std::filesystem::temp_directory_path() / "brink_m4_tests";
    std::filesystem::create_directories(dir);
    const auto formPdf = dir / "acroform_test.pdf";
    if (!GenerateAcroFormPdf(formPdf))
    {
        std::cerr << "FAIL: GenerateAcroFormPdf\n";
        return false;
    }

    brink::MuPdfEngine engine;
    std::string err;
    if (!engine.Open(formPdf.wstring(), err))
    {
        std::cerr << "FAIL: open formPdf (" << err << ")\n";
        return false;
    }

    std::vector<brink::FormFieldInfo> fields;
    if (!engine.GetPageFormFields(0, fields) || fields.size() < 5)
    {
        std::cerr << "FAIL: expected 5 widgets, got " << fields.size() << "\n";
        return false;
    }

    uint32_t textIdx = UINT32_MAX, checkIdx = UINT32_MAX, radioBIdx = UINT32_MAX, comboIdx = UINT32_MAX;
    for (const auto& f : fields)
    {
        if (f.kind == brink::FormFieldKind::Text) textIdx = f.widgetIndex;
        else if (f.kind == brink::FormFieldKind::Checkbox) checkIdx = f.widgetIndex;
        else if (f.kind == brink::FormFieldKind::RadioButton && f.rect.x0 > 200.0f) radioBIdx = f.widgetIndex;
        else if (f.kind == brink::FormFieldKind::ComboBox) comboIdx = f.widgetIndex;
    }
    if (textIdx == UINT32_MAX || checkIdx == UINT32_MAX || radioBIdx == UINT32_MAX || comboIdx == UINT32_MAX)
    {
        std::cerr << "FAIL: missing expected widget kind(s)\n";
        return false;
    }

    brink::PixelBuffer before{};
    engine.RenderLowResPage(0, 512, before);

    std::vector<uint32_t> affected;
    if (!engine.SetFormFieldValue(0, textIdx, "Onur Tester", false, affected, err) ||
        !engine.SetFormFieldValue(0, checkIdx, "", true, affected, err) ||
        !engine.SetFormFieldValue(0, radioBIdx, "", true, affected, err) ||
        !engine.SetFormFieldValue(0, comboIdx, "Japan", false, affected, err))
    {
        std::cerr << "FAIL: SetFormFieldValue (" << err << ")\n";
        return false;
    }

    brink::PixelBuffer after{};
    engine.RenderLowResPage(0, 512, after);
    if (before.bgra == after.bgra)
    {
        std::cerr << "FAIL: rendered pixels did not change after form edit\n";
        return false;
    }

    brink::AnnotationStore store;
    brink::InkStroke sigStroke{};
    sigStroke.pageIndex = 0;
    sigStroke.color = { 0.1f, 0.3f, 0.95f, 1.0f };
    sigStroke.baseWidthPt = 2.0f;
    sigStroke.points = { { 60.0f, 450.0f, 0.5f }, { 180.0f, 460.0f, 0.8f } };
    store.AddStroke(sigStroke);

    brink::SaveRequest req{};
    req.payload = store.BuildSavePayload();
    brink::SaveResult sres{};
    if (!engine.SaveWithAnnotations(req, sres) || !sres.success)
    {
        std::cerr << "FAIL: SaveWithAnnotations on form PDF (" << sres.error << ")\n";
        return false;
    }
    engine.Close();

    // Reopen fresh engine and verify every field persisted!
    brink::MuPdfEngine check;
    if (!check.Open(formPdf.wstring(), err))
    {
        std::cerr << "FAIL: reopen formPdf\n";
        return false;
    }
    std::vector<brink::FormFieldInfo> reloaded;
    if (!check.GetPageFormFields(0, reloaded))
    {
        std::cerr << "FAIL: GetPageFormFields on reload\n";
        return false;
    }

    bool sawText = false, sawCheck = false, sawRadioB = false, sawCombo = false;
    for (const auto& f : reloaded)
    {
        if (f.kind == brink::FormFieldKind::Text && f.value == "Onur Tester") sawText = true;
        if (f.kind == brink::FormFieldKind::Checkbox && f.checked) sawCheck = true;
        if (f.kind == brink::FormFieldKind::RadioButton && f.rect.x0 > 200.0f && f.checked) sawRadioB = true;
        if (f.kind == brink::FormFieldKind::ComboBox && f.value == "Japan") sawCombo = true;
    }
    if (!sawText || !sawCheck || !sawRadioB || !sawCombo)
    {
        std::cerr << "FAIL: form round-trip mismatch text=" << sawText
                  << " check=" << sawCheck << " radioB=" << sawRadioB << " combo=" << sawCombo << "\n";
        return false;
    }

    std::cout << "PASS\n";
    return true;
}

int RunMilestone4Tests()
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    bool ok = true;
    ok = TestPageOpsAndRemapping() && ok;
    ok = TestAcroFormsRoundTrip() && ok;
    if (ok)
    {
        std::cout << "ALL MILESTONE 4 TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "ONE OR MORE MILESTONE 4 TESTS FAILED.\n";
    return 1;
}

bool TestMilestone5Features()
{
    std::cout << "[M5] TestMilestone5Features... ";
    const auto dir = std::filesystem::temp_directory_path() / "brink_m5_tests";
    std::filesystem::create_directories(dir);
    const auto pdfPath = dir / "m5_test.pdf";
    if (!GenerateSyntheticPdf(pdfPath, 2))
    {
        std::cerr << "FAIL: generate PDF\n";
        return false;
    }

    brink::MuPdfEngine engine;
    std::string err;
    if (!engine.Open(pdfPath.wstring(), err) || engine.PageCount() != 2)
    {
        std::cerr << "FAIL: open PDF (" << err << ")\n";
        return false;
    }

    // 1. Case-sensitive vs case-insensitive search ("brink" vs "BRINK")
    std::vector<brink::SearchMatch> mInsens, mSensUpper, mSensExact;
    engine.SearchPageText(0, "BRINK", mInsens, false);
    engine.SearchPageText(0, "BRINK", mSensUpper, true);
    engine.SearchPageText(0, "brink", mSensExact, true);
    if (mInsens.empty() || !mSensUpper.empty() || mSensExact.empty())
    {
        std::cerr << "FAIL: case-sensitive search insens=" << mInsens.size()
                  << " upper=" << mSensUpper.size() << " exact=" << mSensExact.size() << "\n";
        return false;
    }

    // 2. Duplicate page 0 => 3 pages; Insert blank page at index 1 => 4 pages.
    if (!engine.DuplicatePages({ 0 }, err) || engine.PageCount() != 3)
    {
        std::cerr << "FAIL: DuplicatePages (" << err << ")\n";
        return false;
    }
    if (!engine.InsertBlankPage(1, 595.28f, 841.89f, err) || engine.PageCount() != 4)
    {
        std::cerr << "FAIL: InsertBlankPage (" << err << ")\n";
        return false;
    }

    // 3. Shapes (Rect, RoundedRect, Ellipse, Line, Arrow) + Transparent Bold/Italic FreeText round-trip
    brink::PixelBuffer before{};
    engine.RenderLowResPage(1, 512, before);

    brink::AnnotationStore store;
    const brink::ShapeKind kinds[] = {
        brink::ShapeKind::Rectangle,
        brink::ShapeKind::RoundedRect,
        brink::ShapeKind::Ellipse,
        brink::ShapeKind::Line,
        brink::ShapeKind::Arrow
    };
    for (int i = 0; i < 5; ++i)
    {
        brink::ShapeAnnot sh{};
        sh.pageIndex = 1;
        sh.kind = kinds[i];
        sh.x0 = 60.0f + i * 80.0f;
        sh.y0 = 100.0f;
        sh.x1 = sh.x0 + 60.0f;
        sh.y1 = 160.0f;
        sh.strokeColor = { 0.86f, 0.15f, 0.15f, 1.0f };
        sh.strokeWidthPt = 2.5f;
        store.AddShape(sh);
    }

    brink::FreeTextAnnot ft{};
    ft.pageIndex = 1;
    ft.rect = { 60.0f, 220.0f, 280.0f, 270.0f };
    ft.text = "Transparent Bold Italic";
    ft.hasBackground = false;
    ft.bold = true;
    ft.italic = true;
    ft.fontSizePt = 16.0f;
    store.AddFreeText(ft);

    brink::SaveRequest req{};
    req.payload = store.BuildSavePayload();
    brink::SaveResult sres{};
    if (!engine.SaveWithAnnotations(req, sres) || !sres.success)
    {
        std::cerr << "FAIL: SaveWithAnnotations M5 (" << sres.error << ")\n";
        return false;
    }

    brink::DocumentProperties props{};
    if (!engine.GetDocumentProperties(props) || props.pageCount != 4 || props.fileSizeBytes == 0)
    {
        std::cerr << "FAIL: GetDocumentProperties\n";
        return false;
    }
    engine.Close();

    brink::MuPdfEngine reload;
    if (!reload.Open(pdfPath.wstring(), err) || reload.PageCount() != 4)
    {
        std::cerr << "FAIL: reload M5 PDF\n";
        return false;
    }
    brink::PixelBuffer after{};
    reload.RenderLowResPage(1, 512, after);
    if (before.bgra == after.bgra)
    {
        std::cerr << "FAIL: blank page rendered pixels unchanged after shapes/freetext save\n";
        return false;
    }

    // 4. AppStateStore M5 fields round-trip
    const auto stateFile = dir / "state_m5.json";
    brink::PersistedAppState st{};
    st.themeMode = brink::AppThemeMode::Dark;
    st.darkPaperInDarkMode = true;
    st.verticalTabs = true;
    st.toolPresets.shapeKind = brink::ShapeKind::Arrow;
    st.toolPresets.shapeWidthPt = 4.0f;
    brink::AppStateStore::RecordFileOpened(st, pdfPath.wstring());
    brink::AppStateStore::UpdateRecentMeta(st, pdfPath.wstring(), 4, 12345);
    if (!brink::AppStateStore::Save(stateFile.wstring(), st))
    {
        std::cerr << "FAIL: AppStateStore::Save\n";
        return false;
    }
    brink::PersistedAppState loaded{};
    brink::RecentFileMeta meta{};
    if (!brink::AppStateStore::Load(stateFile.wstring(), loaded) ||
        loaded.themeMode != brink::AppThemeMode::Dark ||
        !loaded.darkPaperInDarkMode ||
        !loaded.verticalTabs ||
        loaded.toolPresets.shapeKind != brink::ShapeKind::Arrow ||
        !brink::AppStateStore::TryGetRecentMeta(loaded, pdfPath.wstring(), meta) ||
        meta.pageCount != 4 || meta.fileSizeBytes != 12345)
    {
        std::cerr << "FAIL: AppStateStore M5 round-trip\n";
        return false;
    }

    std::cout << "PASS\n";
    return true;
}

int RunMilestone5Tests()
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    if (TestMilestone5Features())
    {
        std::cout << "ALL MILESTONE 5 TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "ONE OR MORE MILESTONE 5 TESTS FAILED.\n";
    return 1;
}

int RunMilestone6Bench(const std::filesystem::path& pdfPath)
{
    using clock = std::chrono::steady_clock;
    const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };

    // Metric A: 10-run Open() average on 500-page PDF
    double openSumMs = 0.0;
    constexpr int kOpenRuns = 10;
    for (int r = 0; r < kOpenRuns; ++r)
    {
        brink::MuPdfEngine eng;
        std::string err;
        const auto t0 = clock::now();
        if (!eng.Open(pdfPath.wstring(), err))
        {
            std::cerr << "Bench open failed: " << err << "\n";
            return 1;
        }
        const auto t1 = clock::now();
        openSumMs += ms(t0, t1);
    }
    const double openAvgMs = openSumMs / kOpenRuns;

    brink::MuPdfEngine eng;
    std::string err;
    eng.Open(pdfPath.wstring(), err);
    const uint32_t pageCount = eng.PageCount();

    // Metric B: Full-document Search across all pages (non-matching rare term = worst-case full scan)
    const double rssBeforeSearch = WorkingSetMB();
    const auto ts0 = clock::now();
    size_t totalHits = 0;
    for (uint32_t p = 0; p < pageCount; ++p)
    {
        std::vector<brink::SearchMatch> hits;
        eng.SearchPageText(p, "QuantumNonExistentTerm", hits, false);
        totalHits += hits.size();
    }
    const auto ts1 = clock::now();
    const double searchMissMs = ms(ts0, ts1);

    // Search with matches on every page
    const auto ts2 = clock::now();
    for (uint32_t p = 0; p < pageCount; ++p)
    {
        std::vector<brink::SearchMatch> hits;
        eng.SearchPageText(p, "MuPDF", hits, false);
        totalHits += hits.size();
    }
    const auto ts3 = clock::now();
    const double searchHitMs = ms(ts2, ts3);
    const double rssAfterSearch = WorkingSetMB();

    // Metric C: Tile Cold & Warm rendering (60 sampled pages)
    brink::PixelBuffer pix{};
    const uint32_t sampleCount = std::min(pageCount, 60u);
    const uint32_t step = std::max(1u, pageCount / sampleCount);
    const auto tc0 = clock::now();
    for (uint32_t p = 0; p < pageCount; p += step)
    {
        eng.RenderTile(p, 2.0f, 0, 0, 512, 512, pix);
    }
    const auto tc1 = clock::now();
    const auto tw0 = clock::now();
    for (uint32_t p = 0; p < pageCount; p += step)
    {
        eng.RenderTile(p, 2.5f, 256, 256, 512, 512, pix);
    }
    const auto tw1 = clock::now();
    const double coldTileMs = ms(tc0, tc1) / sampleCount;
    const double warmTileMs = ms(tw0, tw1) / sampleCount;

    // Metric D: 120Hz Render-loop AnnotationStore query cost (10,000 frames x 2 visible pages)
    brink::AnnotationStore store;
    size_t sink = 0;
    const auto ta0 = clock::now();
    for (int f = 0; f < 10000; ++f)
    {
        for (uint32_t p = 0; p < 2; ++p)
        {
            if (store.HasAnyAnnotations())
            {
                sink += store.GetPageStrokes(p).size();
                sink += store.GetPageHighlights(p).size();
                sink += store.GetPageFreeTexts(p).size();
                sink += store.GetPageStickyNotes(p).size();
                sink += store.GetPageShapes(p).size();
            }
        }
    }
    const auto ta1 = clock::now();
    const double annotQueryMs = ms(ta0, ta1);

    std::printf(
        "[BENCH-M6] pages=%u | openAvg=%.2f ms | searchMiss=%.2f ms | searchHit=%.2f ms (hits=%zu) | searchRss=%.1f->%.1f MB | coldTile=%.3f ms | warmTile=%.3f ms | annotQuery10k=%.3f ms (sink=%zu)\n",
        pageCount, openAvgMs, searchMissMs, searchHitMs, totalHits, rssBeforeSearch, rssAfterSearch, coldTileMs, warmTileMs, annotQueryMs, sink);
    return 0;
}

bool TestMilestone6EdgeCases()
{
    namespace fs = std::filesystem;
    std::cout << "[M6] TestMilestone6EdgeCases... ";
    const fs::path dir = fs::temp_directory_path() / "brink_m6_tests";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // 1. Regression: Shapes-ONLY save on a page with no highlights/freetext/notes!
    {
        const fs::path shapePdf = dir / "shapes_only.pdf";
        CHECK_TRUE(GenerateSyntheticPdf(shapePdf, 1), "Generate shapes_only.pdf");
        brink::MuPdfEngine eng;
        std::string err;
        CHECK_TRUE(eng.Open(shapePdf.wstring(), err), "Open shapes_only.pdf");
        brink::PixelBuffer before{};
        eng.RenderTile(0, 2.0f, 0, 0, 600, 600, before);

        brink::AnnotationStore store;
        brink::ShapeAnnot rect{};
        rect.pageIndex = 0;
        rect.kind = brink::ShapeKind::Rectangle;
        rect.x0 = 100.0f; rect.y0 = 100.0f;
        rect.x1 = 220.0f; rect.y1 = 200.0f;
        rect.strokeColor = { 0.90f, 0.10f, 0.10f, 1.0f };
        rect.strokeWidthPt = 4.0f;
        store.AddShape(rect);

        // Test border-only shape eraser: swiping through hollow interior MUST NOT erase it!
        store.BeginEraseGesture();
        CHECK_TRUE(!store.ApplyWholeStrokeErase(0, 150.0f, 140.0f, 170.0f, 160.0f, 6.0f),
            "Hollow rectangle interior swipe should not erase border shape");
        CHECK_TRUE(!store.EndEraseGesture(), "Interior miss should not create undo entry");
        CHECK_TRUE(store.GetPageShapes(0).size() == 1, "Shape should still exist");

        // Swiping across the top border MUST erase it AND be cleanly Undoable!
        store.BeginEraseGesture();
        CHECK_TRUE(store.ApplyWholeStrokeErase(0, 140.0f, 92.0f, 140.0f, 108.0f, 5.0f),
            "Border swipe must erase rectangle");
        CHECK_TRUE(store.EndEraseGesture(), "Shape erase gesture must commit undo entry");
        CHECK_TRUE(store.GetPageShapes(0).empty(), "Shape should be erased");
        CHECK_TRUE(store.Undo(), "Undo shape erase must succeed");
        CHECK_TRUE(store.GetPageShapes(0).size() == 1, "Shape must be restored by Undo");

        brink::SaveRequest req{};
        req.payload = store.BuildSavePayload();
        brink::SaveResult sres{};
        CHECK_TRUE(eng.SaveWithAnnotations(req, sres) && sres.success, "Save shapes-only PDF failed: " + sres.error);
        eng.Close();

        brink::MuPdfEngine check;
        CHECK_TRUE(check.Open(shapePdf.wstring(), err), "Reopen shapes_only.pdf");
        brink::PixelBuffer after{};
        check.RenderTile(0, 2.0f, 0, 0, 600, 600, after);
        const auto px = SamplePixel(after, 320, 200); // top border at (160, 100) * 2
        CHECK_TRUE(px.r > 180 && px.g < 70 && px.b < 70, "Shapes-only save must render red border after reload");
    }

    // 2. Regression: FreeText edit (UpdateFreeTextFull) + second incremental save!
    {
        const fs::path ftPdf = dir / "freetext_resave.pdf";
        CHECK_TRUE(GenerateSyntheticPdf(ftPdf, 1), "Generate freetext_resave.pdf");
        brink::MuPdfEngine eng;
        std::string err;
        CHECK_TRUE(eng.Open(ftPdf.wstring(), err), "Open freetext_resave.pdf");

        brink::AnnotationStore store;
        brink::FreeTextAnnot ft{};
        ft.pageIndex = 0;
        ft.rect = { 60.0f, 60.0f, 260.0f, 100.0f };
        ft.text = "Initial";
        ft.textColor = { 0.85f, 0.1f, 0.1f, 1.0f };
        const uint64_t id1 = store.AddFreeText(ft);

        brink::SaveRequest r1{};
        r1.payload = store.BuildSavePayload();
        brink::SaveResult sr1{};
        CHECK_TRUE(eng.SaveWithAnnotations(r1, sr1) && sr1.success, "First FreeText save");
        store.MarkSaved(r1.payload);

        // Edit text + move box far down on page, then save AGAIN
        ft.text = "Updated Bold Text";
        ft.rect = { 60.0f, 400.0f, 320.0f, 450.0f };
        ft.bold = true;
        ft.fontSizePt = 18.0f;
        CHECK_TRUE(store.UpdateFreeTextFull(id1, ft), "UpdateFreeTextFull must return true");
        auto p2 = store.BuildSavePayload();
        CHECK_TRUE(p2.annotNamesToDelete.size() == 1 && p2.freeTextsToAdd.size() == 1,
            "Edited FreeText must allocate fresh ID for delete+add delta save");

        brink::SaveRequest r2{};
        r2.payload = std::move(p2);
        brink::SaveResult sr2{};
        CHECK_TRUE(eng.SaveWithAnnotations(r2, sr2) && sr2.success, "Second FreeText save");
        eng.Close();
    }

    // 3. Corrupt / truncated PDF must fail cleanly without crashing
    {
        const fs::path corruptPdf = dir / "corrupt.pdf";
        {
            std::ofstream out(corruptPdf, std::ios::binary);
            out << "%PDF-1.7\nGARBAGE_TRUNCATED_CONTENT_12345";
        }
        brink::MuPdfEngine eng;
        std::string err;
        CHECK_TRUE(!eng.Open(corruptPdf.wstring(), err), "Corrupt PDF should fail Open cleanly");
        CHECK_TRUE(!eng.IsOpen() && eng.PageCount() == 0, "Engine should remain closed after failed open");
    }

    // 4. Zero-page valid PDF must open & close cleanly without crashing
    {
        const fs::path zeroPdf = dir / "zero_pages.pdf";
        {
            std::ofstream out(zeroPdf, std::ios::binary);
            out << "%PDF-1.4\n1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n"
                   "2 0 obj\n<< /Type /Pages /Count 0 /Kids [] >>\nendobj\n"
                   "xref\n0 3\n0000000000 65535 f \n0000000009 00000 n \n0000000058 00000 n \n"
                   "trailer\n<< /Size 3 /Root 1 0 R >>\nstartxref\n111\n%%EOF\n";
        }
        brink::MuPdfEngine eng;
        std::string err;
        const bool opened = eng.Open(zeroPdf.wstring(), err);
        if (opened)
        {
            CHECK_TRUE(eng.PageCount() == 0, "Zero-page PDF should report 0 pages");
            brink::PixelBuffer pb{};
            CHECK_TRUE(!eng.RenderLowResPage(0, 256, pb), "RenderLowResPage(0) on 0-page PDF must return false");
            std::vector<brink::SearchMatch> hits;
            CHECK_TRUE(!eng.SearchPageText(0, "test", hits, false), "Search on 0-page PDF must return false");
            eng.Close();
        }
    }

    // 5. Prefilter search accuracy parity: multi-word, case-sensitive, case-insensitive, rare & common
    {
        const fs::path sPdf = dir / "search_parity.pdf";
        CHECK_TRUE(GenerateSyntheticPdf(sPdf, 20), "Generate search_parity.pdf");
        brink::MuPdfEngine eng;
        std::string err;
        CHECK_TRUE(eng.Open(sPdf.wstring(), err), "Open search_parity.pdf");
        std::vector<brink::SearchMatch> m1, m2, m3, m4;
        eng.SearchPageText(0, "quick brown fox", m1, false);
        eng.SearchPageText(0, "QUICK BROWN", m2, true);
        eng.SearchPageText(0, "Page 1 of 20", m3, true);
        eng.SearchPageText(19, "Page 20 of 20", m4, true);
        CHECK_TRUE(m1.size() == 36, "Expected 36 hits for 'quick brown fox' on page 0");
        CHECK_TRUE(m2.empty(), "Expected 0 case-sensitive hits for 'QUICK BROWN'");
        CHECK_TRUE(m3.size() == 1 && m4.size() == 1, "Expected exact title hits on page 0 and page 19");
        eng.Close();
    }

    fs::remove_all(dir, ec);
    std::cout << "PASS\n";
    return true;
}

int RunMilestone6Tests()
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    if (TestMilestone6EdgeCases())
    {
        std::cout << "ALL MILESTONE 6 TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "ONE OR MORE MILESTONE 6 TESTS FAILED.\n";
    return 1;
}

} // namespace

int wmain(int argc, wchar_t* argv[])
{
    if (argc < 2)
    {
        std::cout << "Usage:\n"
                  << "  stress_bench.exe --test-m2\n"
                  << "  stress_bench.exe --generate <output.pdf> [pages=500]\n"
                  << "  stress_bench.exe <file.pdf | folder_of_pdfs>\n";
        return 0;
    }

    std::wstring arg1 = argv[1];
    if (arg1 == L"--test-m2")
    {
        return RunMilestone2Tests();
    }
    if (arg1 == L"--test-m3")
    {
        return RunMilestone3Tests();
    }
    if (arg1 == L"--test-m4")
    {
        return RunMilestone4Tests();
    }
    if (arg1 == L"--test-m5")
    {
        return RunMilestone5Tests();
    }
    if (arg1 == L"--test-m6")
    {
        return RunMilestone6Tests();
    }
    if (arg1 == L"--bench-m6")
    {
        std::filesystem::path p = (argc >= 3) ? std::filesystem::path(argv[2]) : std::filesystem::path(L"test_pdfs\\stress_500.pdf");
        return RunMilestone6Bench(p);
    }
    if (arg1 == L"--generate")
    {
        if (argc < 3)
        {
            std::cerr << "Missing output path for --generate.\n";
            return 1;
        }
        int pages = (argc >= 4) ? std::max(1, _wtoi(argv[3])) : 500;
        std::filesystem::path outPath(argv[2]);
        if (outPath.has_parent_path())
        {
            std::filesystem::create_directories(outPath.parent_path());
        }
        if (!GenerateSyntheticPdf(outPath, pages))
        {
            return 1;
        }
        std::cout << "Generated " << pages << "-page synthetic PDF: " << outPath.string() << "\n";
        return BenchmarkPdf(outPath);
    }

    std::filesystem::path target(arg1);
    if (!std::filesystem::exists(target))
    {
        std::cerr << "Path not found: " << target.string() << "\n";
        return 1;
    }

    int failures = 0;
    if (std::filesystem::is_directory(target))
    {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(target))
        {
            if (entry.is_regular_file())
            {
                auto ext = entry.path().extension().wstring();
                std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
                if (ext == L".pdf")
                {
                    failures += BenchmarkPdf(entry.path());
                }
            }
        }
    }
    else
    {
        failures += BenchmarkPdf(target);
    }

    return failures > 0 ? 1 : 0;
}
