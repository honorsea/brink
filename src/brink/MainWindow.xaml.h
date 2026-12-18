#pragma once

#include "MainWindow.g.h"
#include "DocumentSession.h"
#include "Graphics\GraphicsDevice.h"
#include "Graphics\TileRenderer.h"
#include "Ink\InkInputController.h"
#include "Viewport\ViewportController.h"
#include "AppStateStore.h"

#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace winrt::brink::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();
        ~MainWindow();

        void OpenFile(const std::wstring& filePath);
        void OpenFileInNewTab(const std::wstring& filePath);

        // TabView events
        void OnTabSelectionChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
        void OnAddTabClicked(
            winrt::Microsoft::UI::Xaml::Controls::TabView const& sender,
            winrt::Windows::Foundation::IInspectable const& args);
        void OnTabCloseRequested(
            winrt::Microsoft::UI::Xaml::Controls::TabView const& sender,
            winrt::Microsoft::UI::Xaml::Controls::TabViewTabCloseRequestedEventArgs const& args);
        void OnTabDroppedOutside(
            winrt::Microsoft::UI::Xaml::Controls::TabView const& sender,
            winrt::Microsoft::UI::Xaml::Controls::TabViewTabDroppedOutsideEventArgs const& args);
        void OnTabTearOutWindowRequested(
            winrt::Microsoft::UI::Xaml::Controls::TabView const& sender,
            winrt::Microsoft::UI::Xaml::Controls::TabViewTabTearOutWindowRequestedEventArgs const& args);
        void OnTabTearOutRequested(
            winrt::Microsoft::UI::Xaml::Controls::TabView const& sender,
            winrt::Microsoft::UI::Xaml::Controls::TabViewTabTearOutRequestedEventArgs const& args);

        // Canvas events
        void OnCanvasLoaded(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnCanvasSizeChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const& args);
        void OnCanvasCompositionScaleChanged(
            winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& sender,
            winrt::Windows::Foundation::IInspectable const& args);
        void OnCanvasPointerPressed(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
        void OnCanvasPointerMoved(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
        void OnCanvasPointerReleased(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
        void OnCanvasPointerCaptureLost(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
        void OnCanvasPointerWheelChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);

        // Toolbar commands
        void OnSidebarToggleClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSidebarToggleChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnOpenClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSaveClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSearchButtonClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnToolSelected(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnColorSwatchClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnWidthPresetClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSmartHighlightToggled(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnPressureToggled(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnTouchDrawToggled(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnUndoClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnRedoClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

        // Layout menu
        void OnLayoutContinuousClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnLayoutSinglePageClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnLayoutTwoPageClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnCoverOffsetToggled(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnFitWidthClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnFitPageClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnFullScreenClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

        // Lazy Sidebar events
        void OnSidebarTabClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSidebarCloseClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnOutlineItemClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);
        void OnThumbnailItemClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);
        void OnThumbnailContainerChanging(
            winrt::Microsoft::UI::Xaml::Controls::ListViewBase const& sender,
            winrt::Microsoft::UI::Xaml::Controls::ContainerContentChangingEventArgs const& args);
        void OnSearchBoxKeyDown(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
        void OnSearchTextChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::TextChangedEventArgs const& args);
        void OnSearchPrevClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSearchNextClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSearchResultSelected(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
        void OnAnnotationItemClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);

        // Deferred inline /FreeText and /Text popup events
        void OnFreeTextKeyDown(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
        void OnFreeTextCommitClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnFreeTextDeleteClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnStickyNoteSaveClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnStickyNoteDeleteClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnStickyNoteCloseClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

        // Root drag/drop & keyboard
        void OnRootDragOver(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::DragEventArgs const& args);
        void OnRootDrop(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::DragEventArgs const& args);
        void OnRootKeyDown(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);

    private:
        // Session helpers
        ::brink::DocumentSession* CreateSession(const std::wstring& title);
        ::brink::DocumentSession* ActiveSession() noexcept;
        const ::brink::DocumentSession* ActiveSession() const noexcept;
        ::brink::DocumentSession* FindSession(uint64_t sessionId) noexcept;
        ::brink::DocumentSession* FindSessionByTab(winrt::Microsoft::UI::Xaml::Controls::TabViewItem const& tab) noexcept;
        void AttachWorkerCallbacks(::brink::DocumentSession& session);
        void SwitchToSession(uint64_t sessionId);
        void SaveCurrentSessionViewport();
        void UpdateTabHeader(::brink::DocumentSession& session);
        void RequestCloseSession(uint64_t sessionId);
        winrt::fire_and_forget ConfirmCloseDirtySessionAsync(uint64_t sessionId);
        void FinalizeCloseSession(uint64_t sessionId);
        void TearOutSessionToNewWindow(uint64_t sessionId);

        // UI & rendering
        void ConfigureTitleBar();
        void ApplyWindowGeometryFromState();
        void CaptureWindowGeometryToState();
        void PersistState();
        void PopulateRecentFilesUi();
        void UpdateCanvasSize();
        void RequestRender();
        void RenderFrame();
        void UpdateStatusText();
        void SelectTool(::brink::InkTool tool);
        void RefreshToolbarUi();
        void RefreshStylePreview();
        void RefreshUndoDirtyUi();
        void SetLayoutMode(::brink::ReadingLayoutMode mode, bool coverOffset);
        void ToggleFullScreen();
        void JumpToPage(uint32_t pageIndex, float destYPt = 0.0f, bool animate = true);

        // Lazy sidebar helpers (x:Load="False")
        bool EnsureSidebarLoaded();
        void OpenSidebar(::brink::SidebarTab tab);
        void CloseSidebar();
        void SwitchSidebarTab(::brink::SidebarTab tab);
        void RefreshOutlineList();
        void RefreshThumbnailsGrid();
        void RefreshSearchResultsList();
        void RefreshAnnotationsList();
        void NavigateSearch(int delta);
        void ApplyThumbnailPixels(uint32_t pageIndex, const ::brink::PixelBuffer& pixels);

        // Text selection & smart highlight helpers
        void EnsureTextExtracted(uint32_t pageIndex);
        bool UpdateSelectionFromDrag(uint32_t pageIndex, float ax, float ay, float bx, float by, bool smartHighlightPreview);
        bool SelectWordOrLineAt(uint32_t pageIndex, float xPt, float yPt, bool wholeLine);
        void CopySelectionToClipboard();
        void HighlightCurrentSelection();

        // Deferred inline editors (x:Load="False")
        void OpenFreeTextEditor(uint32_t pageIndex, uint64_t existingId, float clickXPt, float clickYPt);
        void CommitFreeTextEditor();
        void HideFreeTextEditor();
        void OpenStickyNotePopup(uint32_t pageIndex, uint64_t existingId, float clickXPt, float clickYPt);
        void HideStickyNotePopup();

        // Saving
        void TriggerSave(bool forceSaveAsCopy);
        void BeginSaveToPath(::brink::DocumentSession& session, const std::wstring& targetPath, bool saveAsCopy);
        winrt::fire_and_forget OpenFilePickerAsync();
        winrt::fire_and_forget SaveCopyPickerAsync();
        winrt::fire_and_forget ShowSignatureSaveDialogAsync(uint64_t sessionId);

        winrt::Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        std::unique_ptr<::brink::GraphicsDevice> m_graphics;
        std::unique_ptr<::brink::TileRenderer> m_renderer;
        std::unique_ptr<::brink::ViewportController> m_viewport;
        std::unique_ptr<::brink::InkInputController> m_inkInput;

        std::vector<std::unique_ptr<::brink::DocumentSession>> m_sessions;
        uint64_t m_nextSessionId = 1;
        uint64_t m_activeSessionId = 0;
        bool m_suppressTabSelectionEvent = false;

        ::brink::PersistedAppState m_appState{};
        std::wstring m_statePath;
        ::brink::InkToolSettings m_toolSettings{};
        bool m_isFullScreen = false;

        // Sidebar state (materialized strictly on demand into SidebarHost)
        bool m_sidebarLoaded = false;
        bool m_sidebarOpen = false;
        ::brink::SidebarTab m_activeSidebarTab = ::brink::SidebarTab::Outline;
        uint64_t m_lastAnnotationsSidebarRev = 0;
        std::vector<::brink::OutlineItem> m_displayedOutline;
        std::vector<::brink::MarkupSummary> m_displayedMarkups;
        std::unordered_map<uint32_t, winrt::Microsoft::UI::Xaml::Controls::Image> m_thumbnailImages;

        // Lazy sidebar UI controls
        winrt::Microsoft::UI::Xaml::Controls::Border m_sidebarPanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideOutlineBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideThumbsBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideSearchBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideMarksBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_outlinePanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_outlineEmptyText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ListView m_outlineListView{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::GridView m_thumbnailsGridView{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_searchPanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBox m_searchInputBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_searchStatusText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ListView m_searchResultsListView{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_annotationsPanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_annotationsEmptyText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ListView m_annotationsListView{ nullptr };

        // Lazy inline editor controls
        winrt::Microsoft::UI::Xaml::Controls::Border m_freeTextBorder{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBox m_freeTextInputBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_stickyPopupBorder{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBox m_stickyNoteInputBox{ nullptr };

        // Accessor shims matching existing code paths
        winrt::Microsoft::UI::Xaml::Controls::Border SidebarPanel() const { return m_sidebarPanel; }
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton SideOutlineBtn() const { return m_sideOutlineBtn; }
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton SideThumbsBtn() const { return m_sideThumbsBtn; }
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton SideSearchBtn() const { return m_sideSearchBtn; }
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton SideMarksBtn() const { return m_sideMarksBtn; }
        winrt::Microsoft::UI::Xaml::Controls::Grid OutlinePanel() const { return m_outlinePanel; }
        winrt::Microsoft::UI::Xaml::Controls::TextBlock OutlineEmptyText() const { return m_outlineEmptyText; }
        winrt::Microsoft::UI::Xaml::Controls::ListView OutlineListView() const { return m_outlineListView; }
        winrt::Microsoft::UI::Xaml::Controls::GridView ThumbnailsGridView() const { return m_thumbnailsGridView; }
        winrt::Microsoft::UI::Xaml::Controls::Grid SearchPanel() const { return m_searchPanel; }
        winrt::Microsoft::UI::Xaml::Controls::TextBox SearchInputBox() const { return m_searchInputBox; }
        winrt::Microsoft::UI::Xaml::Controls::TextBlock SearchStatusText() const { return m_searchStatusText; }
        winrt::Microsoft::UI::Xaml::Controls::ListView SearchResultsListView() const { return m_searchResultsListView; }
        winrt::Microsoft::UI::Xaml::Controls::Grid AnnotationsPanel() const { return m_annotationsPanel; }
        winrt::Microsoft::UI::Xaml::Controls::TextBlock AnnotationsEmptyText() const { return m_annotationsEmptyText; }
        winrt::Microsoft::UI::Xaml::Controls::ListView AnnotationsListView() const { return m_annotationsListView; }
        winrt::Microsoft::UI::Xaml::Controls::Border FreeTextEditorBorder() const { return m_freeTextBorder; }
        winrt::Microsoft::UI::Xaml::Controls::TextBox FreeTextInputBox() const { return m_freeTextInputBox; }
        winrt::Microsoft::UI::Xaml::Controls::Border StickyNotePopupBorder() const { return m_stickyPopupBorder; }
        winrt::Microsoft::UI::Xaml::Controls::TextBox StickyNoteInputBox() const { return m_stickyNoteInputBox; }

        // Pointer drag state for text selection / smart highlight
        bool m_textDragActive = false;
        bool m_textDragIsSmartHighlight = false;
        uint32_t m_textDragPointerId = 0;
        uint32_t m_textDragPage = 0;
        float m_textDragStartXPt = 0.0f;
        float m_textDragStartYPt = 0.0f;
        ::brink::TextSelectionSpan m_smartHighlightPending{};
        std::chrono::steady_clock::time_point m_lastClickTime{};
        float m_lastClickX = 0.0f;
        float m_lastClickY = 0.0f;
        int m_clickStreak = 0;

        // Inline /FreeText editing state
        bool m_freeTextLoaded = false;
        bool m_freeTextEditing = false;
        bool m_freeTextIsNew = false;
        uint64_t m_freeTextId = 0;
        uint32_t m_freeTextPage = 0;
        ::brink::PdfRect m_freeTextRect{};

        // Inline /Text sticky note popup state
        bool m_stickyPopupLoaded = false;
        bool m_stickyPopupOpen = false;
        bool m_stickyIsNew = false;
        uint64_t m_stickyId = 0;
        uint32_t m_stickyPage = 0;
        float m_stickyXPt = 0.0f;
        float m_stickyYPt = 0.0f;

        std::atomic<bool> m_renderScheduled{ false };
        bool m_canvasReady = false;
        bool m_syncingControls = false;
        std::wstring m_pendingOpenPath;

        // Cached status values to avoid redundant XAML TextBlock layout passes at 120Hz.
        uint32_t m_lastStatusPage = 0;
        uint32_t m_lastStatusTotal = 0;
        int m_lastStatusZoomPct = -1;
        int m_lastStatusCacheTenthsMb = -1;
        std::wstring m_lastStatusSuffix;
    };
}

namespace winrt::brink::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
