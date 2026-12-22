#pragma once

#include "MainWindow.g.h"
#include "AppStateStore.h"
#include "DocumentSession.h"
#include "DocumentWorker.h"
#include "Graphics\GraphicsDevice.h"
#include "Graphics\TileRenderer.h"
#include "Ink\InkInputController.h"
#include "Viewport\ViewportController.h"

#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Playback.h>
#include <winrt/Windows.Media.SpeechSynthesis.h>

#include <commctrl.h>
#include <deque>
#include <memory>
#include <unordered_map>
#include <vector>

namespace winrt::brink::implementation
{

enum class BarMode : uint8_t { Reading = 0, Markup = 1, ReadAloud = 2 };

struct MainWindow : MainWindowT<MainWindow>
{
    MainWindow();
    ~MainWindow();

    void OpenFile(std::wstring const& filePath);
    void OpenFileInNewTab(std::wstring const& filePath);
    bool HasOpenDocumentInActiveTab() const;
    void AdoptSession(std::shared_ptr<::brink::DocumentSession> session);

    // XAML event handlers
    void OnCanvasLoaded(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnCanvasSizeChanged(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnCanvasCompositionScaleChanged(winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const&, winrt::Windows::Foundation::IInspectable const&);
    void OnCanvasPointerPressed(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnCanvasPointerMoved(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnCanvasPointerReleased(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnCanvasPointerCaptureLost(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnCanvasPointerWheelChanged(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnCanvasRightTapped(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const&);

    void OnOpenClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSaveClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSaveAsClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPrintClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnShareClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnDocumentPropertiesClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);

    void OnToolSelected(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnTouchDrawToggled(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnUndoClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRedoClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSelectWholeEraserClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSelectPrecisionEraserClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnClearPageInkClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnClearAllInkClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);

    void OnEnterMarkupModeClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnExitMarkupModeClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnEnterReadAloudClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnExitReadAloudClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnReadAloudPlayPauseClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnReadAloudPrevClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnReadAloudNextClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnOpenVoiceOptionsClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnOpenPenFlyoutClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnOpenHighlighterFlyoutClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnOpenShapesFlyoutClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRotateCurrentPageCwClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);

    void OnZoomOutClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnZoomInClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnZoomPresetClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnThemeOptionClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnLanguageOptionClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnDarkPaperToggled(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSearchButtonClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPageJumpKeyDown(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
    void OnPageJumpLostFocus(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnTitleBarRightTapped(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const&);
    void OnToolbarRightTapped(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const&);

    void OnSidebarToggleChanged(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnLayoutContinuousToggled(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnLayoutSinglePageClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnLayoutTwoPageClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnLayoutMultiPageClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnCoverOffsetToggled(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnFitWidthClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnFitPageClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnFullScreenClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnOrganizePagesClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnOcrPageClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnToggleSplitViewClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnToggleSplitOrientationClicked(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRootSizeChanged(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnToolbarLayoutChanged(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnSplitterPointerEntered(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnSplitterPointerExited(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnSplitSplitterPressed(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnSplitSplitterMoved(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnSplitSplitterReleased(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);

    void OnTabSelectionChanged(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnAddTabClicked(winrt::Microsoft::UI::Xaml::Controls::TabView const&, winrt::Windows::Foundation::IInspectable const&);
    void OnTabCloseRequested(winrt::Microsoft::UI::Xaml::Controls::TabView const&, winrt::Microsoft::UI::Xaml::Controls::TabViewTabCloseRequestedEventArgs const&);
    void OnTabDroppedOutside(winrt::Microsoft::UI::Xaml::Controls::TabView const&, winrt::Microsoft::UI::Xaml::Controls::TabViewTabDroppedOutsideEventArgs const&);

    void OnRootDragOver(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::DragEventArgs const&);
    void OnRootDrop(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::DragEventArgs const&);
    void OnRootKeyDown(winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);

    // Public helpers used by split implementation TUs
    HWND GetHwnd() const noexcept;
    bool IsDarkEffectiveTheme();
    winrt::Microsoft::UI::Xaml::ElementTheme EffectiveElementTheme() const;
    void ApplyThemeToElement(winrt::Microsoft::UI::Xaml::FrameworkElement const& fe) const;
    void ApplyThemeToFlyout(winrt::Microsoft::UI::Xaml::Controls::Primitives::FlyoutBase const& f) const;

private:
    static LRESULT CALLBACK TitleBarSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR subId, DWORD_PTR refData);

    // Core & Window lifecycle (MainWindow.xaml.cpp)
    void ConfigureTitleBar();
    void ApplyPersistedWindowGeometry();
    void CaptureAndSaveAppState();
    void SaveActiveSessionReadingState();
    void UpdateCanvasSize();
    void RequestRender();
    void RenderFrame();
    void UpdateStatusText();
    void HandleDiscretePageStep(int delta);
    void ShutdownAllResources();

    // Active pane routing (Primary vs Split Screen)
    bool IsSplitFocused() const noexcept;
    void SetSplitFocused(bool focused);
    ::brink::TileRenderer* ActiveRenderer() const noexcept;
    ::brink::ViewportController* ActiveViewport() const noexcept;
    void RequestActivePaneRender();

    // Tabs & Sessions (UI/MainWindow_Tabs.cpp)
    std::shared_ptr<::brink::DocumentSession> CreateSession(bool select);
    void EnsureSessionWorker(const std::shared_ptr<::brink::DocumentSession>& s);
    std::shared_ptr<::brink::DocumentSession> ActiveSession() const;
    std::shared_ptr<::brink::DocumentSession> FindSession(uint64_t sid) const;
    std::shared_ptr<::brink::DocumentSession> FindSessionByTab(winrt::Microsoft::UI::Xaml::Controls::TabViewItem const& tab) const;
    void AttachWorkerCallbacks(const std::shared_ptr<::brink::DocumentSession>& s);
    void SwitchToSession(uint64_t sessionId);
    void OpenFileInSession(const std::shared_ptr<::brink::DocumentSession>& s, std::wstring const& path);
    void UpdateTabHeader(const std::shared_ptr<::brink::DocumentSession>& s);
    bool IsSessionDirty(const std::shared_ptr<::brink::DocumentSession>& s) const;
    void RequestCloseSession(uint64_t sessionId);
    void FinalizeCloseSession(uint64_t sessionId);
    void ReopenClosedTab();
    void TearOutSessionToNewWindow(uint64_t sessionId);
    void PopulateRecentFilesUi(bool force = false);
    void RefreshVerticalTabsList();
    winrt::Windows::Foundation::IAsyncAction ConfirmCloseDirtySessionAsync(uint64_t sessionId);
    winrt::Windows::Foundation::IAsyncAction ConfirmCloseWindowAsync();

    // Chrome, Theme, Modes, Share, Print, Save, Dialogs (UI/MainWindow_Chrome.cpp)
    void SetBarMode(BarMode mode);
    void ApplyThemeAndChromeColors();
    void ApplyLocalization();
    void SyncTabThemeAndColors();
    void ApplyVerticalTabsMode(bool enabled, bool openSidebar = true);
    void UpdateResponsiveToolbar(double widthDip);
    void UpdateCenterToolbarAlignment();
    void ApplyDarkPaperState();
    void ApplyLayoutOptions(const ::brink::LayoutOptions& next);
    winrt::Windows::Foundation::IAsyncAction ShowMultiPageDialogAsync();
    void ToggleFullScreen();
    void JumpToPage(uint32_t pageIndex, bool centerInView = false, bool animate = true);
    void RefreshToolbarUi();
    void ShowTitleBarContextMenu(winrt::Windows::Foundation::Point pt);
    void ShowCanvasContextMenu(winrt::Windows::Foundation::Point pt, bool hasSelection, std::string linkUri = {});
    void TriggerSaveActiveSession(bool saveAsCopy);
    void TriggerPrintActiveFile();
    void TriggerPrintLegacyGdi(std::wstring const& title, ::brink::DocumentWorker* worker, uint64_t docId, uint32_t pageCount);
    void CleanupPrintResources();
    void TriggerShareActiveFile();
    winrt::Windows::Foundation::IAsyncAction ShowSignatureSaveDialogAsync(uint64_t sid, std::wstring defaultName);
    winrt::Windows::Foundation::IAsyncAction ShowSaveAsPickerAsync(uint64_t sid, std::wstring defaultName, bool saveAsCopy);
    winrt::Windows::Foundation::IAsyncAction PickAndOpenFileAsync();
    winrt::Windows::Foundation::IAsyncAction ShowDocumentPropertiesDialogAsync(uint64_t sid);

    // Input, Selection & Shortcuts (UI/MainWindow_Input.cpp)
    void RequestVisiblePageText(uint32_t pageIndex);
    void UpdateTextSelectionRange(uint32_t pageIndex, uint32_t c0, uint32_t c1);
    void CopySelectionToClipboard(bool plainText = false);
    void ClearTextSelection();
    void CommitSmartHighlightFromSelection();
    void SetCanvasCursor(bool handCursor);
    void HandleForwardedPenEvent(const ::brink::ForwardedPenEvent& ev);
    void HandleCanvasPointerDown(float xDip, float yDip, winrt::Microsoft::UI::Xaml::Input::Pointer const& capturePtr, bool& handled);
    void HandleCanvasPointerMove(float xDip, float yDip, bool& handled);
    void HandleCanvasPointerUp(float xDip, float yDip, winrt::Microsoft::UI::Xaml::Input::Pointer const& releasePtr, bool& handled);
    void HandleCanvasPointerCancel();

    // Deferred Sidebar (UI/MainWindow_Sidebar.cpp)
    void EnsureSidebarLoaded();
    void SetSidebarVisible(bool visible, ::brink::SidebarTab tab);
    void UpdateSidebarTabVisuals();
    void RefreshSidebarForActiveSession();
    void PopulateOutlineList();
    void PopulateThumbnailsList();
    void PopulateAnnotationsList();
    void RefreshSearchResultsUi();
    void JumpToSearchMatch(int32_t index);
    void ScheduleVisibleThumbnails();
    void TriggerSearchFromInput();

    // Deferred Organize Pages (UI/MainWindow_Organizer.cpp)
    void SyncOrganizerCard(winrt::Microsoft::UI::Xaml::Controls::StackPanel const& sp, uint32_t pageIndex, uint32_t totalPages);
    void OpenPageOrganizer();
    void ClosePageOrganizer();
    void RefreshPageOrganizerGrid();
    void ApplyIncrementalOrganizerOp(const ::brink::PageOpResult& res);
    void RequestOrganizerThumbnail(uint32_t pageIndex);
    void UpdateOrganizerActionButtons();
    std::vector<uint32_t> GetSelectedOrganizerPages() const;
    void DispatchPageOp(::brink::PageOpRequest req);
    winrt::Windows::Foundation::IAsyncAction PickMergePdfAsync();
    winrt::Windows::Foundation::IAsyncAction PickExtractPdfAsync(std::vector<uint32_t> pages);

    // Deferred Inline Overlays: FreeText, StickyNote, AcroForms, Shape & Stroke Edit (UI/MainWindow_Overlays.cpp)
    void OpenFreeTextEditor(uint32_t pageIndex, float xPt, float yPt, uint64_t existingId, float initialWidthPt = 200.0f);
    void CommitFreeTextEditor(bool saveChanges);
    void OpenStickyNotePopup(uint32_t pageIndex, float xPt, float yPt, uint64_t existingId);
    void CloseStickyNotePopup(bool saveChanges);
    void RepositionActiveInlineOverlay();
    void CloseAllInlineOverlays(bool commit);
    void RequestVisiblePageFormFields();
    void TryHandleFormFieldClick(uint32_t pageIndex, float xPt, float yPt);
    void OpenFormFieldEditor(const ::brink::FormFieldInfo& field);
    void CloseFormFieldEditor(bool commit);
    void SelectShapeForEdit(uint64_t shapeId);
    void ClearShapeSelection();
    void ShowSelectedShapeToolbar();
    void SelectStrokeForEdit(uint64_t strokeId);
    void ClearStrokeSelection();
    void ShowSelectedStrokeToolbar();

    // Windows.Media.Ocr Snipping-Tool-style Text Actions overlay (UI/MainWindow_Overlays.cpp)
    winrt::Windows::Foundation::IAsyncAction RunOcrOnCurrentPageAsync();
    void CloseOcrOverlay();

    // Deferred Split-Screen Dual-Pane view (UI/MainWindow_Split.cpp)
    void OpenSplitView(std::wstring const& filePath = {}, uint32_t initialPage = 0);
    void CloseSplitView();
    void LoadSplitDocument(std::wstring const& filePath, uint32_t initialPage = 0);
    void ApplySplitOrientationLayout();
    void SyncSplitPaneFrom(bool fromPrimary);
    void HandleSplitDiscretePageStep(int delta);
    void UpdateSplitCanvasSize();
    void RequestSplitRender();
    void RenderSplitFrame();
    void ShutdownSplitView();

    // Snipping-Tool-style Flyouts (UI/MainWindow_Flyouts.cpp)
    void ShowInkFlyout(bool isHighlighter, winrt::Microsoft::UI::Xaml::FrameworkElement const& anchor);
    void ShowShapesFlyout(winrt::Microsoft::UI::Xaml::FrameworkElement const& anchor);

    // Read Aloud (UI/MainWindow_ReadAloud.cpp)
    struct ReadSentence { uint32_t pageIndex = 0; std::string text; std::vector<::brink::TextQuad> quads; };
    void StartReadAloud(uint32_t startPage, uint32_t startCharIdx = 0);
    void StopReadAloudSpeech();
    void BuildReadAloudSentencesForPage(uint32_t pageIndex);
    void SpeakCurrentReadAloudSentence();
    void AdvanceReadAloudSentence(int delta);
    winrt::Windows::Foundation::IAsyncAction SpeakSentenceAsync(uint64_t token, std::string text);

    // Core subsystems
    winrt::Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
    std::unique_ptr<::brink::GraphicsDevice> m_graphics;
    std::unique_ptr<::brink::TileRenderer> m_renderer;
    std::unique_ptr<::brink::ViewportController> m_viewport;
    std::unique_ptr<::brink::InkInputController> m_inkInput;

    // App state & sessions
    std::wstring m_statePath;
    ::brink::PersistedAppState m_appState{};
    ::brink::InkToolSettings m_toolSettings{};
    std::vector<std::shared_ptr<::brink::DocumentSession>> m_sessions;
    std::deque<std::wstring> m_closedTabPaths;
    uint64_t m_nextSessionId = 1, m_activeSessionId = 0;

    // Modes & chrome flags
    BarMode m_barMode = BarMode::Reading;
    bool m_canvasReady = false, m_renderScheduled = false, m_syncingControls = false;
    bool m_sidebarOpen = false, m_fullScreen = false, m_verticalTabs = false, m_organizerOpen = false;
    bool m_subclassInstalled = false, m_isClosed = false;
    bool m_allowCloseWithoutPrompt = false, m_closePromptOpen = false, m_closeWindowAfterSave = false;
    ::brink::SidebarTab m_sidebarTab = ::brink::SidebarTab::Outline;
    ::brink::AppThemeMode m_themeMode = ::brink::AppThemeMode::System;
    ::brink::AppLanguage m_language = ::brink::AppLanguage::System;
    bool m_darkPaperInDarkMode = false;
    winrt::Microsoft::UI::Xaml::Controls::Primitives::FlyoutBase m_activeToolFlyout{ nullptr };
    std::wstring m_lastRecentSignature;

    // Input drag states
    bool m_middlePanning = false;
    double m_middleLastX = 0, m_middleLastY = 0;
    bool m_selectingText = false, m_selDragStarted = false, m_smartHighlighting = false;
    double m_selPressX = 0, m_selPressY = 0;
    uint64_t m_lastClickMs = 0;
    int m_clickStreak = 0;
    double m_lastClickX = 0, m_lastClickY = 0;
    uint32_t m_selPage = 0, m_selAnchorChar = 0, m_pendingSelectAllPage = UINT32_MAX;
    std::vector<::brink::TextQuad> m_previewHlQuads;
    std::string m_previewHlText;
    bool m_drawingShape = false;
    ::brink::ShapeAnnot m_dragShape{};

    // Selected shape move/resize/reconfigure state
    uint64_t m_selectedShapeId = 0;
    ::brink::ShapeAnnot m_selectedShapeSnapshot{};
    int m_shapeDragHandle = -1; // -1=none, 0=move body, 1..8=box handles, 10=p0, 11=p1, 20..22=triangle vertices
    float m_shapeDragStartXPt = 0, m_shapeDragStartYPt = 0;
    ::brink::ShapeAnnot m_shapeDragOrig{};
    winrt::Microsoft::UI::Xaml::Controls::Border m_shapeMiniBar{ nullptr };

    // Selected individual ink stroke move/resize/recolor state
    uint64_t m_selectedStrokeId = 0;
    ::brink::InkStroke m_selectedStrokeSnapshot{};
    int m_strokeDragHandle = -1; // -1=none, 0=move body, 1=TL, 2=TR, 3=BR, 4=BL
    float m_strokeDragStartXPt = 0, m_strokeDragStartYPt = 0;
    ::brink::InkStroke m_strokeDragOrig{};
    winrt::Microsoft::UI::Xaml::Controls::Border m_strokeMiniBar{ nullptr };

    bool m_cursorIsHand = false, m_cursorIsSizeWE = false;

    // Resizable sidebar, OCR & split-screen state
    double m_sidebarWidth = 296.0;
    bool m_resizingSidebar = false;
    double m_sidebarResizeStartX = 0.0, m_sidebarResizeStartW = 296.0;
    bool m_ocrActive = false;
    std::function<void()> m_ocrSelectAllFn, m_ocrCopySelectedFn;

    bool m_splitOpen = false, m_splitCanvasReady = false, m_splitRenderScheduled = false;
    bool m_splitSyncScroll = false, m_splitFocused = false, m_splitHorizontal = false, m_syncingSplitScroll = false;
    bool m_resizingSplit = false, m_splitMiddlePanning = false;
    double m_splitRatio = 0.5, m_splitDragStartPos = 0.0, m_splitDragStartRatio = 0.5;
    double m_splitMiddleLastX = 0.0, m_splitMiddleLastY = 0.0;
    std::wstring m_splitFilePath;
    uint64_t m_splitDocId = 0;
    uint32_t m_splitPendingInitialPage = 0;
    ::brink::DocumentMetadata m_splitMetadata{};
    ::brink::LayoutOptions m_splitLayout{};
    ::brink::ZoomFitMode m_splitZoomFitMode = ::brink::ZoomFitMode::FitWidth;
    std::unique_ptr<::brink::DocumentWorker> m_splitWorker;
    std::unique_ptr<::brink::GraphicsDevice> m_splitGraphics;
    std::unique_ptr<::brink::TileRenderer> m_splitRenderer;
    std::unique_ptr<::brink::ViewportController> m_splitViewport;
    winrt::Microsoft::UI::Xaml::Controls::Grid m_splitRoot{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Border m_splitHeader{ nullptr }, m_splitFocusStrip{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel m_splitCanvas{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::TextBlock m_splitTitleText{ nullptr }, m_splitPageText{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_splitSyncBtn{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Button m_splitOrientBtn{ nullptr };

    // Inline overlay state
    bool m_editingFreeText = false;
    uint32_t m_ftPage = 0;
    uint64_t m_ftExistingId = 0;
    ::brink::PdfRect m_ftRect{};
    ::brink::InkColor m_ftTextColor{ 0.10f, 0.10f, 0.12f, 1.0f };
    bool m_ftBold = false, m_ftItalic = false, m_ftMoving = false, m_ftResizing = false;
    float m_ftFontSizePt = 12.0f;
    double m_ftMoveStartX = 0, m_ftMoveStartY = 0;
    double m_ftResizeStartX = 0, m_ftResizeStartW = 200.0;
    ::brink::PdfRect m_ftMoveStartRect{};
    bool m_placingFreeText = false;
    uint32_t m_ftDragPage = 0;
    float m_ftDragStartXPt = 0, m_ftDragStartYPt = 0;
    winrt::Microsoft::UI::Xaml::Controls::Border m_ftDragPreview{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::TextBox m_ftTextBox{ nullptr };
    winrt::Microsoft::UI::Xaml::FrameworkElement m_ftContainer{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Border m_ftMiniBar{ nullptr };

    bool m_editingNote = false;
    uint32_t m_notePage = 0;
    uint64_t m_noteExistingId = 0;
    float m_noteXPt = 0, m_noteYPt = 0;
    winrt::Microsoft::UI::Xaml::Controls::TextBox m_noteTextBox{ nullptr };
    winrt::Microsoft::UI::Xaml::FrameworkElement m_noteContainer{ nullptr };

    bool m_editingForm = false;
    ::brink::FormFieldInfo m_activeFormField{};
    winrt::Microsoft::UI::Xaml::FrameworkElement m_formContainer{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::TextBox m_formTextBox{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::PasswordBox m_formPassBox{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::ComboBox m_formComboBox{ nullptr };

    // Deferred Sidebar handles
    bool m_sidebarLoaded = false;
    winrt::Microsoft::UI::Xaml::Controls::Border m_sidebarPanel{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Button m_tabBtnTabs{ nullptr }, m_tabBtnOutline{ nullptr }, m_tabBtnThumbs{ nullptr }, m_tabBtnSearch{ nullptr }, m_tabBtnNotes{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Border m_tabIndTabs{ nullptr }, m_tabIndOutline{ nullptr }, m_tabIndThumbs{ nullptr }, m_tabIndSearch{ nullptr }, m_tabIndNotes{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Grid m_verticalTabsContainer{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Grid m_outlineHost{ nullptr }, m_notesHost{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::StackPanel m_verticalTabsList{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::ListView m_outlineListView{ nullptr }, m_searchResultsList{ nullptr }, m_annotationsListView{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::GridView m_thumbnailsGrid{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Grid m_searchPanel{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::TextBox m_searchInputBox{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_searchCaseToggle{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::TextBlock m_outlineEmptyText{ nullptr }, m_searchStatusText{ nullptr }, m_annotationsEmptyText{ nullptr };
    std::unordered_map<uint32_t, winrt::Microsoft::UI::Xaml::Controls::Image> m_thumbnailImages;
    std::unordered_map<uint32_t, winrt::Microsoft::UI::Xaml::Media::Imaging::SoftwareBitmapSource> m_thumbSources;

    // Deferred Organizer handles
    bool m_organizerLoaded = false, m_organizerReordering = false, m_organizerOpPending = false, m_organizerBuiltTr = false;
    winrt::Microsoft::UI::Xaml::Controls::Grid m_organizerPanel{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::GridView m_organizerGrid{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::TextBlock m_organizerStatusText{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Button m_orgMoveLeftBtn{ nullptr }, m_orgMoveRightBtn{ nullptr },
        m_orgRotCcwBtn{ nullptr }, m_orgRotCwBtn{ nullptr }, m_orgDuplicateBtn{ nullptr }, m_orgDeleteBtn{ nullptr }, m_orgExtractBtn{ nullptr };
    std::unordered_map<uint32_t, winrt::Microsoft::UI::Xaml::Controls::Image> m_organizerImages;
    std::vector<uint32_t> m_organizerDragOrderBefore;

    // Read Aloud, Share & Native Print state
    bool m_readAloudPlaying = false;
    uint32_t m_readAloudPage = 0;
    size_t m_readAloudSentenceIdx = 0;
    uint64_t m_readAloudSpeakToken = 0;
    double m_readAloudRate = 1.0;
    std::wstring m_readAloudVoiceId;
    std::vector<ReadSentence> m_readAloudSentences;
    winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer m_synthesizer{ nullptr };
    winrt::Windows::Media::Playback::MediaPlayer m_mediaPlayer{ nullptr };
    winrt::event_token m_mediaEndedToken{};
    winrt::event_token m_shareDataRequestedToken{};
    winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager m_shareManager{ nullptr };

    winrt::Windows::Graphics::Printing::PrintManager m_printManager{ nullptr };
    winrt::event_token m_printTaskRequestedToken{};
    winrt::Microsoft::UI::Xaml::Printing::PrintDocument m_printDoc{ nullptr };
    winrt::Windows::Graphics::Printing::IPrintDocumentSource m_printDocSource{ nullptr };
    std::wstring m_printTitle;
    ::brink::DocumentWorker* m_printWorker = nullptr;
    uint64_t m_printDocId = 0;
    uint32_t m_printPageCount = 0, m_printCurrentPage = 0;
    std::vector<uint32_t> m_printPageIndices;
    winrt::Windows::Graphics::Printing::PrintPageDescription m_printPageDesc{};
    bool m_printFitToPage = true;
};

} // namespace winrt::brink::implementation

namespace winrt::brink::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};
}
