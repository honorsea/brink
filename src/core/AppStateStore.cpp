#include "AppStateStore.h"
#include "CoreUtils.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace brink
{

namespace
{

using json = nlohmann::json;

std::wstring NormalizeKey(const std::wstring& p)
{
    std::wstring out = p;
    for (auto& ch : out) ch = (ch == L'/') ? L'\\' : static_cast<wchar_t>(towlower(ch));
    return out;
}

json ColorToJson(const InkColor& c) { return json::array({ c.r, c.g, c.b, c.a }); }
void JsonToColor(const json& j, InkColor& out)
{
    if (!j.is_array() || j.size() < 4) return;
    out.r = std::clamp(j[0].get<float>(), 0.0f, 1.0f);
    out.g = std::clamp(j[1].get<float>(), 0.0f, 1.0f);
    out.b = std::clamp(j[2].get<float>(), 0.0f, 1.0f);
    out.a = std::clamp(j[3].get<float>(), 0.0f, 1.0f);
}

int64_t NowUnixSec()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace

std::wstring AppStateStore::DefaultStatePath()
{
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    return (len == 0 || len >= std::size(buf))
        ? L"state.json"
        : (std::filesystem::path(buf) / L"brink" / L"state.json").wstring();
}

bool AppStateStore::Load(const std::wstring& path, PersistedAppState& outState)
{
    outState = PersistedAppState{};
    if (path.empty()) return false;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in.is_open()) return false;

    json root;
    try { in >> root; } catch (...) { return false; }
    if (!root.is_object()) return false;

    try
    {
        if (auto it = root.find("window"); it != root.end() && it->is_object())
        {
            const auto& w = *it;
            outState.window = {
                w.value("valid", false), w.value("x", 0), w.value("y", 0),
                std::max(480, w.value("width", 1280)), std::max(320, w.value("height", 820)),
                w.value("maximized", false)
            };
        }
        if (auto it = root.find("toolPresets"); it != root.end() && it->is_object())
        {
            const auto& t = *it;
            auto& p = outState.toolPresets;
            if (t.contains("penColor")) JsonToColor(t["penColor"], p.penColor);
            p.penWidthPt = std::clamp(t.value("penWidthPt", 2.0f), 0.5f, 24.0f);
            if (t.contains("highlighterColor")) JsonToColor(t["highlighterColor"], p.highlighterColor);
            p.highlighterWidthPt = std::clamp(t.value("highlighterWidthPt", 16.0f), 4.0f, 64.0f);
            p.eraserRadiusPt = std::clamp(t.value("eraserRadiusPt", 10.0f), 2.0f, 64.0f);
            p.pressureSensitive = t.value("pressureSensitive", true);
            p.drawWithTouchOrMouse = t.value("drawWithTouchOrMouse", false);
            p.usePrecisionEraser = t.value("usePrecisionEraser", false);
            p.autoShape = t.value("autoShape", false);
            p.highlighterMode = (t.value("highlighterMode", 0) == 1) ? HighlighterMode::Freehand : HighlighterMode::SmartText;
            const int shKind = t.value("shapeKind", 0);
            if (shKind >= 0 && shKind <= 5) p.shapeKind = static_cast<ShapeKind>(shKind);
            if (t.contains("shapeColor")) JsonToColor(t["shapeColor"], p.shapeColor);
            if (t.contains("shapeFillColor")) JsonToColor(t["shapeFillColor"], p.shapeFillColor);
            p.shapeHasStroke = t.value("shapeHasStroke", true);
            p.shapeHasFill = t.value("shapeHasFill", false);
            p.shapeWidthPt = std::clamp(t.value("shapeWidthPt", 2.0f), 0.5f, 16.0f);
        }

        if (root.contains("defaultPageMode"))
        {
            if (int v = root.value("defaultPageMode", 0); v >= 0 && v <= 2) outState.defaultPageMode = static_cast<PageViewMode>(v);
            outState.defaultContinuousScroll = root.value("defaultContinuousScroll", true);
        }
        else if (root.contains("defaultLayout"))
        {
            const int legacy = root.value("defaultLayout", 0);
            outState.defaultPageMode = (legacy == 2) ? PageViewMode::TwoPage : PageViewMode::SinglePage;
            outState.defaultContinuousScroll = (legacy == 0);
        }
        outState.defaultTwoPageCoverOffset = root.value("defaultTwoPageCoverOffset", true);
        outState.defaultMultiPageCount = std::clamp(root.value("defaultMultiPageCount", 4u), 2u, 16u);
        outState.splitHorizontal = root.value("splitHorizontal", false);
        if (int v = root.value("themeMode", 0); v >= 0 && v <= 2) outState.themeMode = static_cast<AppThemeMode>(v);
        if (int v = root.value("language", 0); v >= 0 && v <= 2) outState.language = static_cast<AppLanguage>(v);
        outState.darkPaperInDarkMode = root.value("darkPaperInDarkMode", false);
        outState.verticalTabs = root.value("verticalTabs", false);

        if (auto it = root.find("recentMeta"); it != root.end() && it->is_object())
        {
            for (auto m = it->begin(); m != it->end(); ++m)
            {
                if (!m.value().is_object()) continue;
                outState.recentMeta[Utf8ToWide(m.key())] = {
                    Utf8ToWide(m.value().value("filePath", std::string{})),
                    m.value().value("pageCount", 0u),
                    m.value().value("fileSizeBytes", 0ull),
                    m.value().value("lastOpenedUnixSec", 0ll)
                };
            }
        }
        if (auto it = root.find("recentFiles"); it != root.end() && it->is_array())
        {
            for (const auto& item : *it)
            {
                if (item.is_string() && outState.recentFiles.size() < kMaxRecentFiles)
                    if (auto p = Utf8ToWide(item.get<std::string>()); !p.empty()) outState.recentFiles.push_back(std::move(p));
            }
        }
        if (auto it = root.find("fileStates"); it != root.end() && it->is_object())
        {
            for (auto f = it->begin(); f != it->end(); ++f)
            {
                if (!f.value().is_object()) continue;
                FileReadingState fs{};
                fs.lastPage = f.value().value("lastPage", 0u);
                fs.zoom = std::clamp(f.value().value("zoom", 0.0f), 0.0f, 8.0f);
                if (f.value().contains("pageMode"))
                {
                    const int pm = f.value().value("pageMode", 0);
                    fs.pageMode = (pm >= 0 && pm <= 2) ? static_cast<PageViewMode>(pm) : PageViewMode::SinglePage;
                    fs.continuousScroll = f.value().value("continuousScroll", true);
                }
                else
                {
                    const int lm = f.value().value("layout", 0);
                    fs.pageMode = (lm == 2) ? PageViewMode::TwoPage : PageViewMode::SinglePage;
                    fs.continuousScroll = (lm == 0);
                }
                fs.twoPageCoverOffset = f.value().value("twoPageCoverOffset", true);
                fs.multiPageCount = std::clamp(f.value().value("multiPageCount", 4u), 2u, 16u);
                outState.fileStates[Utf8ToWide(f.key())] = fs;
            }
        }
    }
    catch (...) { return false; }
    return true;
}

bool AppStateStore::Save(const std::wstring& path, const PersistedAppState& state)
{
    if (path.empty()) return false;
    std::error_code ec;
    if (std::filesystem::path target(path); target.has_parent_path())
        std::filesystem::create_directories(target.parent_path(), ec);

    const auto& p = state.toolPresets;
    json root = {
        { "version", 2 },
        { "window", {
            { "valid", state.window.valid }, { "x", state.window.x }, { "y", state.window.y },
            { "width", state.window.width }, { "height", state.window.height }, { "maximized", state.window.maximized }
        }},
        { "toolPresets", {
            { "penColor", ColorToJson(p.penColor) }, { "penWidthPt", p.penWidthPt },
            { "highlighterColor", ColorToJson(p.highlighterColor) }, { "highlighterWidthPt", p.highlighterWidthPt },
            { "eraserRadiusPt", p.eraserRadiusPt }, { "pressureSensitive", p.pressureSensitive },
            { "drawWithTouchOrMouse", p.drawWithTouchOrMouse }, { "usePrecisionEraser", p.usePrecisionEraser },
            { "autoShape", p.autoShape }, { "highlighterMode", static_cast<int>(p.highlighterMode) },
            { "shapeKind", static_cast<int>(p.shapeKind) }, { "shapeColor", ColorToJson(p.shapeColor) },
            { "shapeFillColor", ColorToJson(p.shapeFillColor) }, { "shapeHasStroke", p.shapeHasStroke }, { "shapeHasFill", p.shapeHasFill },
            { "shapeWidthPt", p.shapeWidthPt }
        }},
        { "defaultPageMode", static_cast<int>(state.defaultPageMode) },
        { "defaultContinuousScroll", state.defaultContinuousScroll },
        { "defaultTwoPageCoverOffset", state.defaultTwoPageCoverOffset },
        { "defaultMultiPageCount", state.defaultMultiPageCount },
        { "splitHorizontal", state.splitHorizontal },
        { "themeMode", static_cast<int>(state.themeMode) },
        { "language", static_cast<int>(state.language) },
        { "darkPaperInDarkMode", state.darkPaperInDarkMode },
        { "verticalTabs", state.verticalTabs }
    };

    json recents = json::array();
    std::unordered_set<std::wstring> recentKeys;
    for (size_t i = 0; i < std::min(state.recentFiles.size(), kMaxRecentFiles); ++i)
    {
        recents.push_back(WideToUtf8(state.recentFiles[i]));
        recentKeys.insert(NormalizeKey(state.recentFiles[i]));
    }
    root["recentFiles"] = std::move(recents);

    json rmeta = json::object();
    for (const auto& [k, m] : state.recentMeta)
    {
        if (!recentKeys.empty() && !recentKeys.contains(k)) continue; // Prune stale metadata
        rmeta[WideToUtf8(k)] = {
            { "filePath", WideToUtf8(m.filePath) }, { "pageCount", m.pageCount },
            { "fileSizeBytes", m.fileSizeBytes }, { "lastOpenedUnixSec", m.lastOpenedUnixSec }
        };
    }
    root["recentMeta"] = std::move(rmeta);

    json fstates = json::object();
    size_t written = 0;
    auto writeState = [&](const std::wstring& k, const FileReadingState& rs) {
        if (written++ >= kMaxFileStates) return;
        fstates[WideToUtf8(k)] = {
            { "lastPage", rs.lastPage }, { "zoom", rs.zoom },
            { "pageMode", static_cast<int>(rs.pageMode) },
            { "continuousScroll", rs.continuousScroll },
            { "twoPageCoverOffset", rs.twoPageCoverOffset },
            { "multiPageCount", rs.multiPageCount }
        };
    };
    for (const auto& rk : recentKeys)
        if (auto it = state.fileStates.find(rk); it != state.fileStates.end()) writeState(it->first, it->second);
    for (const auto& [k, rs] : state.fileStates)
        if (!recentKeys.contains(k)) writeState(k, rs);
    root["fileStates"] = std::move(fstates);

    const std::string dumped = root.dump(2);
    const std::wstring tmpPath = path + L".tmp";
    HANDLE h = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD bw = 0;
    const BOOL ok = WriteFile(h, dumped.data(), static_cast<DWORD>(dumped.size()), &bw, nullptr);
    CloseHandle(h);
    if (!ok || bw != dumped.size()) { DeleteFileW(tmpPath.c_str()); return false; }
    return AtomicReplaceFile(tmpPath, path);
}

void AppStateStore::RecordFileOpened(PersistedAppState& state, const std::wstring& filePath)
{
    if (filePath.empty()) return;
    const std::wstring key = NormalizeKey(filePath);
    std::erase_if(state.recentFiles, [&](const std::wstring& e) { return NormalizeKey(e) == key; });
    state.recentFiles.insert(state.recentFiles.begin(), filePath);
    if (state.recentFiles.size() > kMaxRecentFiles) state.recentFiles.resize(kMaxRecentFiles);
    auto& meta = state.recentMeta[key];
    meta.filePath = filePath;
    meta.lastOpenedUnixSec = NowUnixSec();
}

void AppStateStore::UpdateRecentMeta(PersistedAppState& state, const std::wstring& filePath, uint32_t pageCount, uint64_t fileSizeBytes)
{
    if (filePath.empty()) return;
    auto& meta = state.recentMeta[NormalizeKey(filePath)];
    meta.filePath = filePath;
    meta.pageCount = pageCount;
    meta.fileSizeBytes = fileSizeBytes;
    meta.lastOpenedUnixSec = NowUnixSec();
}

bool AppStateStore::TryGetRecentMeta(const PersistedAppState& state, const std::wstring& filePath, RecentFileMeta& outMeta)
{
    if (filePath.empty()) return false;
    auto it = state.recentMeta.find(NormalizeKey(filePath));
    if (it == state.recentMeta.end()) return false;
    outMeta = it->second;
    return true;
}

void AppStateStore::UpdateFileState(PersistedAppState& state, const std::wstring& filePath, const FileReadingState& reading)
{
    if (!filePath.empty()) state.fileStates[NormalizeKey(filePath)] = reading;
}

bool AppStateStore::TryGetFileState(const PersistedAppState& state, const std::wstring& filePath, FileReadingState& outReading)
{
    if (filePath.empty()) return false;
    auto it = state.fileStates.find(NormalizeKey(filePath));
    if (it == state.fileStates.end()) return false;
    outReading = it->second;
    return true;
}

} // namespace brink
