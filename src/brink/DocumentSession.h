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

enum class SidebarTab : uint8_t { Tabs = 0, Outline = 1, Thumbnails = 2, Search = 3, Annotations = 4 };
enum class ZoomFitMode : uint8_t { Manual = 0, FitWidth = 1, FitPage = 2 };

struct DocumentSession
{
    uint64_t sessionId = 0;
    uint64_t docId = 0;
    std::wstring filePath;
    std::wstring displayTitle = L"New Tab";
    DocumentMetadata metadata{};

    bool isOpen = false, isOpening = false;
    bool hasDigitalSignatures = false, hasStructuralOrFormEdits = false;
    bool saveInProgress = false, closeAfterSave = false;
    bool hasStylusAutoEnteredMarkup = false;
    std::wstring transientStatusSuffix;

    // Worker is created lazily on first OpenFile so empty New Tabs allocate 0 OS threads & 0 MuPDF contexts.
    std::unique_ptr<DocumentWorker> worker;
    std::unique_ptr<AnnotationStore> annotations;

    bool hasSavedViewport = false;
    float scrollX = 0.0f, scrollY = 0.0f, zoom = 1.333333f;
    uint32_t pendingRestorePage = 0;
    float pendingRestoreZoom = 0.0f;
    bool applyPendingRestoreOnOpen = false;
    LayoutOptions layout{};
    ZoomFitMode zoomFitMode = ZoomFitMode::FitWidth;

    std::unordered_map<uint32_t, PageTextData> textPages;
    std::unordered_set<uint32_t> textPending;

    bool outlineRequested = false, outlineLoaded = false;
    std::vector<OutlineItem> outline;

    std::unordered_set<uint32_t> thumbPending, thumbLoaded;

    std::string searchQuery;
    bool searchMatchCase = false;
    uint64_t activeSearchId = 0;
    bool searchInProgress = false, searchFinished = false;
    uint32_t searchScannedPages = 0;
    std::vector<SearchMatch> searchMatches;
    int32_t activeSearchIndex = -1;

    TextSelectionSpan selection{};
    std::unordered_map<uint32_t, std::vector<FormFieldInfo>> formFieldsByPage;
    std::unordered_set<uint32_t> formFieldsPending;

    winrt::Microsoft::UI::Xaml::Controls::TabViewItem tabItem{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::TextBlock tabTitleBlock{ nullptr };
    winrt::Microsoft::UI::Xaml::Shapes::Ellipse dirtyDot{ nullptr };

    void ResetDocumentCaches()
    {
        isOpen = false; isOpening = false; docId = 0;
        hasDigitalSignatures = false; hasStructuralOrFormEdits = false;
        saveInProgress = false; closeAfterSave = false;
        hasStylusAutoEnteredMarkup = false;
        transientStatusSuffix.clear();
        hasSavedViewport = false;
        zoomFitMode = ZoomFitMode::FitWidth;
        textPages.clear(); textPending.clear();
        outlineRequested = false; outlineLoaded = false; outline.clear();
        thumbPending.clear(); thumbLoaded.clear();
        searchQuery.clear(); activeSearchId = 0; searchInProgress = false; searchFinished = false;
        searchScannedPages = 0; searchMatches.clear(); activeSearchIndex = -1;
        selection = {};
        formFieldsByPage.clear(); formFieldsPending.clear();
        if (annotations) annotations->Clear();
    }
};

} // namespace brink
