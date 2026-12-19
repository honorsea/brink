#pragma once

#include "AnnotationStore.h"
#include "DocumentWorker.h"
#include "MarkupTypes.h"

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace brink
{

enum class SidebarTab : uint8_t
{
    Tabs = 0,
    Outline = 1,
    Thumbnails = 2,
    Search = 3,
    Annotations = 4
};

// Encapsulates all per-tab document state so background tabs drop GPU tiles
// (keeping VRAM lean) while preserving instant resume of scroll, zoom, undo,
// outline, search, and text caches.
struct DocumentSession
{
    uint64_t sessionId = 0;
    uint64_t docId = 0;
    std::wstring filePath;
    std::wstring displayTitle = L"New Tab";
    DocumentMetadata metadata{};

    bool isOpen = false;
    bool isOpening = false;
    bool hasDigitalSignatures = false;
    bool hasStructuralOrFormEdits = false;
    bool saveInProgress = false;
    bool closeAfterSave = false;
    std::wstring transientStatusSuffix;

    std::unique_ptr<DocumentWorker> worker;
    std::unique_ptr<AnnotationStore> annotations;

    // Saved viewport & layout for restoring when switching back to this tab.
    bool hasSavedViewport = false;
    float scrollX = 0.0f;
    float scrollY = 0.0f;
    float zoom = 1.333333f;
    uint32_t pendingRestorePage = 0;
    float pendingRestoreZoom = 0.0f;
    bool applyPendingRestoreOnOpen = false;
    ReadingLayoutMode layoutMode = ReadingLayoutMode::Continuous;
    bool twoPageCoverOffset = true;

    // Lazy per-page structured text cache (populated strictly on demand).
    std::unordered_map<uint32_t, PageTextData> textPages;
    std::unordered_set<uint32_t> textPending;

    // Outline (loaded asynchronously on sidebar open).
    bool outlineRequested = false;
    bool outlineLoaded = false;
    std::vector<OutlineItem> outline;

    // Thumbnails tracking (populated strictly while Thumbnails sidebar tab is visible).
    std::unordered_set<uint32_t> thumbPending;
    std::unordered_set<uint32_t> thumbLoaded;

    // Full-text search state.
    std::string searchQuery;
    bool searchMatchCase = false;
    uint64_t activeSearchId = 0;
    bool searchInProgress = false;
    bool searchFinished = false;
    uint32_t searchScannedPages = 0;
    std::vector<SearchMatch> searchMatches;
    int32_t activeSearchIndex = -1;

    // Current text selection.
    TextSelectionSpan selection{};

    // Lazy AcroForm widget cache (populated strictly on demand per visible page).
    std::unordered_map<uint32_t, std::vector<FormFieldInfo>> formFieldsByPage;
    std::unordered_set<uint32_t> formFieldsPending;

    // TabView header UI handles (owned by TabView visual tree).
    winrt::Microsoft::UI::Xaml::Controls::TabViewItem tabItem{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::TextBlock tabTitleBlock{ nullptr };
    winrt::Microsoft::UI::Xaml::Shapes::Ellipse dirtyDot{ nullptr };
};

} // namespace brink
