#include "MuPdfEngine.h"

#include <Windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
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

} // namespace

int wmain(int argc, wchar_t* argv[])
{
    if (argc < 2)
    {
        std::cout << "Usage:\n"
                  << "  stress_bench.exe --generate <output.pdf> [pages=500]\n"
                  << "  stress_bench.exe <file.pdf | folder_of_pdfs>\n";
        return 0;
    }

    std::wstring arg1 = argv[1];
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
