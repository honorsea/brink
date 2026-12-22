#pragma once

#include "InkTypes.h"
#include "MarkupTypes.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace brink
{

struct WindowPlacementState
{
    bool valid = false;
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 1280;
    int32_t height = 820;
    bool maximized = false;
};

struct FileReadingState
{
    uint32_t lastPage = 0;
    float zoom = 0.0f; // 0 => auto fit-width
    PageViewMode pageMode = PageViewMode::SinglePage;
    bool continuousScroll = true;
    bool twoPageCoverOffset = true;
    uint32_t multiPageCount = 4;
};

enum class AppThemeMode : uint8_t
{
    System = 0,
    Light = 1,
    Dark = 2
};

enum class AppLanguage : uint8_t
{
    System = 0,
    English = 1,
    Turkish = 2
};

struct RecentFileMeta
{
    std::wstring filePath;
    uint32_t pageCount = 0;
    uint64_t fileSizeBytes = 0;
    int64_t lastOpenedUnixSec = 0;
};

struct PersistedAppState
{
    WindowPlacementState window{};
    InkToolSettings toolPresets{};
    PageViewMode defaultPageMode = PageViewMode::SinglePage;
    bool defaultContinuousScroll = true;
    bool defaultTwoPageCoverOffset = true;
    uint32_t defaultMultiPageCount = 4;
    bool splitHorizontal = false;
    AppThemeMode themeMode = AppThemeMode::System;
    AppLanguage language = AppLanguage::System;
    bool darkPaperInDarkMode = false;
    bool verticalTabs = false;
    std::vector<std::wstring> recentFiles;
    std::unordered_map<std::wstring, RecentFileMeta> recentMeta;
    std::unordered_map<std::wstring, FileReadingState> fileStates;
};

// Lightweight atomic JSON persistence at %LOCALAPPDATA%\brink\state.json.
// Zero background timers: written strictly on meaningful changes or clean exit.
class AppStateStore
{
public:
    static constexpr size_t kMaxRecentFiles = 20;
    static constexpr size_t kMaxFileStates = 120;

    static std::wstring DefaultStatePath();

    static bool Load(const std::wstring& path, PersistedAppState& outState);
    static bool Save(const std::wstring& path, const PersistedAppState& state);

    static void RecordFileOpened(PersistedAppState& state, const std::wstring& filePath);
    static void UpdateRecentMeta(PersistedAppState& state, const std::wstring& filePath, uint32_t pageCount, uint64_t fileSizeBytes);
    static bool TryGetRecentMeta(const PersistedAppState& state, const std::wstring& filePath, RecentFileMeta& outMeta);
    static void UpdateFileState(PersistedAppState& state, const std::wstring& filePath, const FileReadingState& reading);
    static bool TryGetFileState(const PersistedAppState& state, const std::wstring& filePath, FileReadingState& outReading);
};

} // namespace brink
