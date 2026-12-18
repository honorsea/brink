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
    ReadingLayoutMode layout = ReadingLayoutMode::Continuous;
    bool twoPageCoverOffset = true;
};

struct PersistedAppState
{
    WindowPlacementState window{};
    InkToolSettings toolPresets{};
    ReadingLayoutMode defaultLayout = ReadingLayoutMode::Continuous;
    bool defaultTwoPageCoverOffset = true;
    std::vector<std::wstring> recentFiles;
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
    static void UpdateFileState(PersistedAppState& state, const std::wstring& filePath, const FileReadingState& reading);
    static bool TryGetFileState(const PersistedAppState& state, const std::wstring& filePath, FileReadingState& outReading);
};

} // namespace brink
