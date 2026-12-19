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
        void OnOrganizePagesClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnShareClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSaveAsClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnPrintClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnDocumentPropertiesClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnThemeOptionClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnDarkPaperToggled(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

        // Mode-swapping Command Bar events
        void OnPageJumpKeyDown(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
        void OnPageJumpLostFocus(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnZoomOutClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnZoomInClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnZoomPresetClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnRotateCurrentPageCwClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnEnterMarkupModeClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnExitMarkupModeClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnEnterReadAloudClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnExitReadAloudClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

        // Markup flyouts & tools
        void OnOpenPenFlyoutClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnOpenHighlighterFlyoutClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSelectWholeEraserClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnSelectPrecisionEraserClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnOpenShapesFlyoutClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

        // Read Aloud controls
        void OnReadAloudPrevClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnReadAloudPlayPauseClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnReadAloudNextClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void OnOpenVoiceOptionsClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

        // Context menus
        void OnTitleBarRightTapped(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const& args);
        void OnCanvasRightTapped(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const& args);
        void OnToolSelected(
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
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideTabsBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideOutlineBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideThumbsBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideSearchBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_sideMarksBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_tabsPanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::StackPanel m_verticalTabsList{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_outlinePanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_outlineEmptyText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ListView m_outlineListView{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::GridView m_thumbnailsGridView{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_searchPanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBox m_searchInputBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_searchMatchCaseBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_searchStatusText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ListView m_searchResultsListView{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_annotationsPanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_annotationsEmptyText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ListView m_annotationsListView{ nullptr };

        // Lazy inline editor controls (FreeText transparent + micro format strip)
        winrt::Microsoft::UI::Xaml::Controls::Grid m_freeTextWrapper{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_freeTextBorder{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBox m_freeTextInputBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_stickyPopupBorder{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBox m_stickyNoteInputBox{ nullptr };
        ::brink::FreeTextAnnot m_freeTextStyle{};
        bool m_freeTextDraggingMove = false;
        float m_freeTextMoveStartX = 0.0f;
        float m_freeTextMoveStartY = 0.0f;
        ::brink::PdfRect m_freeTextMoveOrigRect{};

        // Milestone 5: Command bar mode & chrome tint state
        enum class BarMode : uint8_t { Reading = 0, Markup = 1, ReadAloud = 2 };
        BarMode m_barMode = BarMode::Reading;
        bool m_verticalTabs = false;
        std::vector<std::wstring> m_closedTabPaths;
        void SetBarMode(BarMode mode);
        void AnimateElementEntrance(winrt::Microsoft::UI::Xaml::UIElement const& el, float fromX, float fromY, int durationMs);
        void RefreshDocumentActionStates();
        void ApplyThemeAndChromeColors();
        void ApplyVerticalTabsMode(bool enabled, bool openPanel = true);
        void RefreshVerticalTabsList();
        void CommitPageJump();
        void TriggerShareActiveFile();
        void TriggerPrintActiveFile();
        winrt::fire_and_forget ShowDocumentPropertiesDialogAsync();
        void ShowInkFlyout(bool isHighlighter, winrt::Microsoft::UI::Xaml::FrameworkElement const& anchor);
        void ShowShapesFlyout(winrt::Microsoft::UI::Xaml::FrameworkElement const& anchor);
        void ReopenLastClosedTab();

        // Shape drag preview state
        bool m_shapeDragActive = false;
        uint32_t m_shapeDragPointerId = 0;
        ::brink::ShapeAnnot m_shapeDragCurrent{};

        // Middle-mouse pan state
        bool m_midPanActive = false;
        uint32_t m_midPanPointerId = 0;
        float m_midPanLastX = 0.0f;
        float m_midPanLastY = 0.0f;

        // Read Aloud state (WinRT SpeechSynthesizer + MediaPlayer, 0% CPU when idle)
        struct ReadAloudSentence
        {
            uint32_t pageIndex = 0;
            std::wstring text;
            std::vector<::brink::TextQuad> quads;
        };
        bool m_readAloudPlaying = false;
        bool m_readAloudPaused = false;
        uint32_t m_readAloudPage = 0;
        size_t m_readAloudIndex = 0;
        double m_readAloudRate = 1.0;
        std::wstring m_readAloudVoiceId;
        std::vector<ReadAloudSentence> m_readAloudSentences;
        winrt::Windows::Media::Playback::MediaPlayer m_mediaPlayer{ nullptr };
        winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer m_synthesizer{ nullptr };
        winrt::event_token m_mediaEndedToken{};
        uint64_t m_readAloudGeneration = 0;
        void BuildReadAloudSentences(uint32_t pageIndex, const ::brink::PageTextData& data, uint32_t startChar = 0);
        winrt::fire_and_forget SpeakCurrentSentenceAsync(uint64_t gen);
        void StopReadAloudSpeech();
        void StartReadAloudFrom(uint32_t pageIndex, uint32_t startChar = 0);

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

        // Milestone 4: Deferred Page Organizer overlay (materialized strictly on demand into PageOrganizerHost)
        void OpenPageOrganizer();
        void ClosePageOrganizer();
        void RefreshPageOrganizerGrid();
        std::vector<uint32_t> GetOrganizerSelectedPages() const;
        void OnOrganizerRotateSelected(int deltaCW);
        void OnOrganizerDeleteSelected();
        void OnOrganizerMoveSelected(int delta);
        void OnOrganizerDragCompleted();
        winrt::fire_and_forget OnOrganizerMergePickerAsync();
        winrt::fire_and_forget OnOrganizerExtractPickerAsync();

        bool m_organizerOpen = false;
        winrt::Microsoft::UI::Xaml::Controls::Grid m_organizerRoot{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_organizerCountText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_organizerSelText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_organizerSignedText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::GridView m_organizerGrid{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_orgMoveLeftBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_orgMoveRightBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_orgRotCcwBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_orgRotCwBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_orgDeleteBtn{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_orgExtractBtn{ nullptr };
        std::unordered_map<uint32_t, winrt::Microsoft::UI::Xaml::Controls::Image> m_organizerImages;
        std::unordered_map<uint64_t, winrt::brink::MainWindow> m_pendingTearOutWindows;
        winrt::Microsoft::UI::Xaml::Controls::Flyout m_activeToolFlyout{ nullptr };
        winrt::event_token m_shareDataRequestedToken{};
        void UpdateOrganizerActionButtons();

        // Milestone 4: Lazy AcroForm inspection & floating inline editor
        void EnsureFormFieldsForVisiblePages();
        bool TryHitTestEditableFormField(uint32_t pageIndex, float xPt, float yPt, ::brink::FormFieldInfo& outField) const;
        void OpenFormFieldEditor(const ::brink::FormFieldInfo& field);
        void CommitFormFieldEditor();
        void HideFormFieldEditor();
        bool IsSessionDirty(const ::brink::DocumentSession& s) const noexcept;

        bool m_formEditorActive = false;
        bool m_formEditorSyncing = false;
        uint32_t m_formEditorPage = 0;
        uint32_t m_formEditorWidget = 0;
        ::brink::FormFieldKind m_formEditorKind = ::brink::FormFieldKind::Unknown;
        bool m_formEditorIsPassword = false;
        std::vector<std::string> m_formEditorExportOptions;
        winrt::Microsoft::UI::Xaml::Controls::Border m_formEditorBorder{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBox m_formTextBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::PasswordBox m_formPasswordBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_formComboBox{ nullptr };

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
