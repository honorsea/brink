#include "AppStateStore.h"

#include <nlohmann/json.hpp>
#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace brink
{

namespace
{

using json = nlohmann::json;

std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring NormalizePathKey(const std::wstring& p)
{
    std::wstring out = p;
    std::transform(out.begin(), out.end(), out.begin(), [](wchar_t ch)
    {
        return (ch == L'/') ? L'\\' : static_cast<wchar_t>(towlower(ch));
    });
    return out;
}

json ColorToJson(const InkColor& c)
{
    return json::array({ c.r, c.g, c.b, c.a });
}

void JsonToColor(const json& j, InkColor& out)
{
    if (!j.is_array() || j.size() < 4) return;
    out.r = std::clamp(j[0].get<float>(), 0.0f, 1.0f);
    out.g = std::clamp(j[1].get<float>(), 0.0f, 1.0f);
    out.b = std::clamp(j[2].get<float>(), 0.0f, 1.0f);
    out.a = std::clamp(j[3].get<float>(), 0.0f, 1.0f);
}

} // namespace

std::wstring AppStateStore::DefaultStatePath()
{
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf))
    {
        return L"state.json";
    }
    std::filesystem::path dir = std::filesystem::path(buf) / L"brink";
    return (dir / L"state.json").wstring();
}

bool AppStateStore::Load(const std::wstring& path, PersistedAppState& outState)
{
    outState = PersistedAppState{};
    if (path.empty()) return false;

    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in.is_open()) return false;

    json root;
    try
    {
        in >> root;
    }
    catch (...)
    {
        return false;
    }
    if (!root.is_object()) return false;

    try
    {
        if (root.contains("window") && root["window"].is_object())
        {
            const auto& w = root["window"];
            outState.window.valid = w.value("valid", false);
            outState.window.x = w.value("x", 0);
            outState.window.y = w.value("y", 0);
            outState.window.width = std::max(480, w.value("width", 1280));
            outState.window.height = std::max(320, w.value("height", 820));
            outState.window.maximized = w.value("maximized", false);
        }

        if (root.contains("toolPresets") && root["toolPresets"].is_object())
        {
            const auto& t = root["toolPresets"];
            if (t.contains("penColor")) JsonToColor(t["penColor"], outState.toolPresets.penColor);
            outState.toolPresets.penWidthPt = std::clamp(t.value("penWidthPt", 2.0f), 0.5f, 24.0f);
            if (t.contains("highlighterColor")) JsonToColor(t["highlighterColor"], outState.toolPresets.highlighterColor);
            outState.toolPresets.highlighterWidthPt = std::clamp(t.value("highlighterWidthPt", 16.0f), 4.0f, 64.0f);
            outState.toolPresets.eraserRadiusPt = std::clamp(t.value("eraserRadiusPt", 10.0f), 2.0f, 64.0f);
            outState.toolPresets.pressureSensitive = t.value("pressureSensitive", true);
            outState.toolPresets.drawWithTouchOrMouse = t.value("drawWithTouchOrMouse", false);
            const int hlMode = t.value("highlighterMode", 0);
            outState.toolPresets.highlighterMode = (hlMode == 1)
                ? HighlighterMode::Freehand
                : HighlighterMode::SmartText;
            const int shKind = t.value("shapeKind", 0);
            if (shKind >= 0 && shKind <= 4)
            {
                outState.toolPresets.shapeKind = static_cast<ShapeKind>(shKind);
            }
            if (t.contains("shapeColor")) JsonToColor(t["shapeColor"], outState.toolPresets.shapeColor);
            outState.toolPresets.shapeWidthPt = std::clamp(t.value("shapeWidthPt", 2.0f), 0.5f, 16.0f);
        }

        const int defLayout = root.value("defaultLayout", 0);
        if (defLayout >= 0 && defLayout <= 2)
        {
            outState.defaultLayout = static_cast<ReadingLayoutMode>(defLayout);
        }
        outState.defaultTwoPageCoverOffset = root.value("defaultTwoPageCoverOffset", true);
        const int tm = root.value("themeMode", 0);
        if (tm >= 0 && tm <= 2)
        {
            outState.themeMode = static_cast<AppThemeMode>(tm);
        }
        outState.darkPaperInDarkMode = root.value("darkPaperInDarkMode", false);
        outState.verticalTabs = root.value("verticalTabs", false);

        if (root.contains("recentMeta") && root["recentMeta"].is_object())
        {
            for (auto it = root["recentMeta"].begin(); it != root["recentMeta"].end(); ++it)
            {
                if (!it.value().is_object()) continue;
                RecentFileMeta meta{};
                meta.filePath = Utf8ToWide(it.value().value("filePath", std::string{}));
                meta.pageCount = it.value().value("pageCount", 0u);
                meta.fileSizeBytes = it.value().value("fileSizeBytes", 0ull);
                meta.lastOpenedUnixSec = it.value().value("lastOpenedUnixSec", 0ll);
                outState.recentMeta[Utf8ToWide(it.key())] = std::move(meta);
            }
        }

        if (root.contains("recentFiles") && root["recentFiles"].is_array())
        {
            for (const auto& item : root["recentFiles"])
            {
                if (item.is_string() && outState.recentFiles.size() < kMaxRecentFiles)
                {
                    std::wstring p = Utf8ToWide(item.get<std::string>());
                    if (!p.empty())
                    {
                        outState.recentFiles.push_back(std::move(p));
                    }
                }
            }
        }

        if (root.contains("fileStates") && root["fileStates"].is_object())
        {
            for (auto it = root["fileStates"].begin(); it != root["fileStates"].end(); ++it)
            {
                if (!it.value().is_object()) continue;
                FileReadingState rs{};
                rs.lastPage = it.value().value("lastPage", 0u);
                rs.zoom = std::clamp(it.value().value("zoom", 0.0f), 0.0f, 8.0f);
                const int lm = it.value().value("layout", 0);
                if (lm >= 0 && lm <= 2)
                {
                    rs.layout = static_cast<ReadingLayoutMode>(lm);
                }
                rs.twoPageCoverOffset = it.value().value("twoPageCoverOffset", true);
                outState.fileStates[Utf8ToWide(it.key())] = rs;
            }
        }
    }
    catch (...)
    {
        return false;
    }

    return true;
}

bool AppStateStore::Save(const std::wstring& path, const PersistedAppState& state)
{
    if (path.empty()) return false;

    std::filesystem::path target(path);
    std::error_code ec;
    if (target.has_parent_path())
    {
        std::filesystem::create_directories(target.parent_path(), ec);
    }

    json root = json::object();
    root["version"] = 1;
    root["window"] = {
        { "valid", state.window.valid },
        { "x", state.window.x },
        { "y", state.window.y },
        { "width", state.window.width },
        { "height", state.window.height },
        { "maximized", state.window.maximized }
    };

    root["toolPresets"] = {
        { "penColor", ColorToJson(state.toolPresets.penColor) },
        { "penWidthPt", state.toolPresets.penWidthPt },
        { "highlighterColor", ColorToJson(state.toolPresets.highlighterColor) },
        { "highlighterWidthPt", state.toolPresets.highlighterWidthPt },
        { "eraserRadiusPt", state.toolPresets.eraserRadiusPt },
        { "pressureSensitive", state.toolPresets.pressureSensitive },
        { "drawWithTouchOrMouse", state.toolPresets.drawWithTouchOrMouse },
        { "highlighterMode", static_cast<int>(state.toolPresets.highlighterMode) },
        { "shapeKind", static_cast<int>(state.toolPresets.shapeKind) },
        { "shapeColor", ColorToJson(state.toolPresets.shapeColor) },
        { "shapeWidthPt", state.toolPresets.shapeWidthPt }
    };

    root["defaultLayout"] = static_cast<int>(state.defaultLayout);
    root["defaultTwoPageCoverOffset"] = state.defaultTwoPageCoverOffset;
    root["themeMode"] = static_cast<int>(state.themeMode);
    root["darkPaperInDarkMode"] = state.darkPaperInDarkMode;
    root["verticalTabs"] = state.verticalTabs;

    json rmeta = json::object();
    for (const auto& [k, m] : state.recentMeta)
    {
        rmeta[WideToUtf8(k)] = {
            { "filePath", WideToUtf8(m.filePath) },
            { "pageCount", m.pageCount },
            { "fileSizeBytes", m.fileSizeBytes },
            { "lastOpenedUnixSec", m.lastOpenedUnixSec }
        };
    }
    root["recentMeta"] = std::move(rmeta);

    json recents = json::array();
    for (size_t i = 0; i < std::min(state.recentFiles.size(), kMaxRecentFiles); ++i)
    {
        recents.push_back(WideToUtf8(state.recentFiles[i]));
    }
    root["recentFiles"] = std::move(recents);

    json fstates = json::object();
    size_t written = 0;
    for (const auto& [k, rs] : state.fileStates)
    {
        if (written++ >= kMaxFileStates) break;
        fstates[WideToUtf8(k)] = {
            { "lastPage", rs.lastPage },
            { "zoom", rs.zoom },
            { "layout", static_cast<int>(rs.layout) },
            { "twoPageCoverOffset", rs.twoPageCoverOffset }
        };
    }
    root["fileStates"] = std::move(fstates);

    const std::string dumped = root.dump(2);
    const std::wstring tmpPath = path + L".tmp";

    HANDLE h = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    DWORD bytesWritten = 0;
    const BOOL ok = WriteFile(
        h,
        dumped.data(),
        static_cast<DWORD>(dumped.size()),
        &bytesWritten,
        nullptr);
    if (ok && bytesWritten == dumped.size())
    {
        FlushFileBuffers(h);
    }
    CloseHandle(h);

    if (!ok || bytesWritten != dumped.size())
    {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        if (!ReplaceFileW(path.c_str(), tmpPath.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr))
        {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }
    else
    {
        if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }

    return true;
}

void AppStateStore::RecordFileOpened(PersistedAppState& state, const std::wstring& filePath)
{
    if (filePath.empty()) return;
    const std::wstring key = NormalizePathKey(filePath);
    std::erase_if(state.recentFiles, [&](const std::wstring& existing)
    {
        return NormalizePathKey(existing) == key;
    });
    state.recentFiles.insert(state.recentFiles.begin(), filePath);
    if (state.recentFiles.size() > kMaxRecentFiles)
    {
        state.recentFiles.resize(kMaxRecentFiles);
    }
    auto& meta = state.recentMeta[key];
    meta.filePath = filePath;
    meta.lastOpenedUnixSec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

void AppStateStore::UpdateRecentMeta(PersistedAppState& state, const std::wstring& filePath, uint32_t pageCount, uint64_t fileSizeBytes)
{
    if (filePath.empty()) return;
    auto& meta = state.recentMeta[NormalizePathKey(filePath)];
    meta.filePath = filePath;
    meta.pageCount = pageCount;
    meta.fileSizeBytes = fileSizeBytes;
    meta.lastOpenedUnixSec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

bool AppStateStore::TryGetRecentMeta(const PersistedAppState& state, const std::wstring& filePath, RecentFileMeta& outMeta)
{
    if (filePath.empty()) return false;
    auto it = state.recentMeta.find(NormalizePathKey(filePath));
    if (it == state.recentMeta.end()) return false;
    outMeta = it->second;
    return true;
}

void AppStateStore::UpdateFileState(PersistedAppState& state, const std::wstring& filePath, const FileReadingState& reading)
{
    if (filePath.empty()) return;
    state.fileStates[NormalizePathKey(filePath)] = reading;
}

bool AppStateStore::TryGetFileState(const PersistedAppState& state, const std::wstring& filePath, FileReadingState& outReading)
{
    if (filePath.empty()) return false;
    auto it = state.fileStates.find(NormalizePathKey(filePath));
    if (it == state.fileStates.end()) return false;
    outReading = it->second;
    return true;
}

} // namespace brink
