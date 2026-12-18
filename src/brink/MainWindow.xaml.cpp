#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "MuPdfEngine.h"

#include <winrt/Windows.ApplicationModel.DataTransfer.h>

#include <array>
#include <filesystem>

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Input;
using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Windows::System;

namespace
{

constexpr std::array<::brink::InkColor, 6> kPenColors = {{
    { 0.10f, 0.10f, 0.12f, 1.0f }, // Ink Black
    { 0.11f, 0.36f, 1.00f, 1.0f }, // Cobalt Blue
    { 0.86f, 0.15f, 0.15f, 1.0f }, // Crimson Red
    { 0.09f, 0.64f, 0.29f, 1.0f }, // Forest Green
    { 0.49f, 0.23f, 0.93f, 1.0f }, // Violet
    { 0.92f, 0.35f, 0.05f, 1.0f }  // Burnt Orange
}};

constexpr std::array<::brink::InkColor, 6> kHighlighterColors = {{
    { 1.00f, 0.91f, 0.22f, 0.50f }, // Classic Yellow
    { 0.29f, 0.87f, 0.50f, 0.45f }, // Mint Green
    { 0.22f, 0.74f, 0.97f, 0.45f }, // Sky Blue
    { 0.96f, 0.45f, 0.71f, 0.45f }, // Rose Pink
    { 0.98f, 0.57f, 0.24f, 0.45f }, // Warm Peach
    { 0.75f, 0.52f, 0.99f, 0.45f }  // Soft Lavender
}};

constexpr std::array<float, 4> kPenWidthsPt = { 1.0f, 2.0f, 3.5f, 6.0f };
constexpr std::array<float, 4> kHighlighterWidthsPt = { 10.0f, 16.0f, 24.0f, 32.0f };
constexpr std::array<float, 4> kEraserRadiiPt = { 5.0f, 10.0f, 18.0f, 28.0f };

winrt::Windows::UI::Color ToWinUiColor(const ::brink::InkColor& c, bool forceOpaque = true) noexcept
{
    const auto toByte = [](float v) -> uint8_t
    {
        return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
    };
    return winrt::Windows::UI::ColorHelper::FromArgb(
        forceOpaque ? 255 : toByte(c.a),
        toByte(c.r),
        toByte(c.g),
        toByte(c.b));
}

} // namespace

namespace winrt::brink::implementation
{

MainWindow::MainWindow()
{
    InitializeComponent();
    m_dispatcher = DispatcherQueue();
    ConfigureTitleBar();

    m_worker = std::make_unique<::brink::DocumentWorker>(std::make_unique<::brink::MuPdfEngine>());
    m_graphics = std::make_unique<::brink::GraphicsDevice>();
    m_annotations = std::make_unique<::brink::AnnotationStore>();
    m_renderer = std::make_unique<::brink::TileRenderer>(*m_worker);
    m_renderer->SetAnnotationStore(m_annotations.get());
    m_viewport = std::make_unique<::brink::ViewportController>();
    m_inkInput = std::make_unique<::brink::InkInputController>();

    RefreshToolbarUi();

    auto weakThis = get_weak();
    m_worker->SetCallbacks(
        // onOpen
        [weakThis](uint64_t docId, ::brink::OpenResult&& result)
        {
            auto strong = weakThis.get();
            if (!strong)
            {
                return;
            }
            auto sharedResult = std::make_shared<::brink::OpenResult>(std::move(result));
            strong->m_dispatcher.TryEnqueue([weakThis, docId, sharedResult]()
            {
                auto self = weakThis.get();
                if (!self || docId != self->m_activeDocId)
                {
                    return;
                }

                if (!sharedResult->success)
                {
                    self->DocumentTitleText().Text(L"Failed to open PDF");
                    self->StatusText().Text(winrt::to_hstring(sharedResult->error));
                    return;
                }

                self->EmptyStatePanel().Visibility(Visibility::Collapsed);
                self->MarkupToolbar().Visibility(Visibility::Visible);
                self->SaveButton().IsEnabled(true);

                self->m_activeFilePath = sharedResult->metadata.filePath;
                self->m_hasDigitalSignatures = sharedResult->metadata.hasDigitalSignatures;
                self->SignatureBadgeText().Visibility(
                    self->m_hasDigitalSignatures ? Visibility::Visible : Visibility::Collapsed);
                self->m_transientStatusSuffix.clear();

                // Reset per-document dry ink & undo stack.
                self->m_annotations->Clear();

                // Extract filename for titlebar display.
                const auto& path = sharedResult->metadata.filePath;
                const auto slash = path.find_last_of(L"\\/");
                const std::wstring fileName = (slash != std::wstring::npos) ? path.substr(slash + 1) : path;
                self->DocumentTitleText().Text(fileName);

                self->m_renderer->SetDocument(docId, sharedResult->metadata);
                self->m_viewport->SetContentSize(
                    self->m_renderer->ContentWidthPt(),
                    self->m_renderer->ContentHeightPt());

                const float fitZoom = self->m_renderer->FitWidthZoom(self->m_viewport->State().viewportWidthDip);
                self->m_viewport->SetZoomAndScroll(fitZoom, 0.0f, 0.0f, false);
                self->m_inkInput->UpdateViewportState(self->m_viewport->State());
                self->m_renderer->ScheduleVisibleTiles(self->m_viewport->State(), true);
                self->RefreshUndoDirtyUi();
                self->UpdateStatusText();
                self->RequestRender();
            });
        },
        // onLowRes
        [weakThis](::brink::LowResResult&& result)
        {
            auto strong = weakThis.get();
            if (!strong)
            {
                return;
            }
            auto sharedResult = std::make_shared<::brink::LowResResult>(std::move(result));
            strong->m_dispatcher.TryEnqueue([weakThis, sharedResult]()
            {
                auto self = weakThis.get();
                if (!self || !self->m_canvasReady)
                {
                    return;
                }
                self->m_renderer->OnLowResReady(*self->m_graphics, std::move(*sharedResult));
                self->UpdateStatusText();
                self->RequestRender();
            });
        },
        // onTile
        [weakThis](::brink::TileResult&& result)
        {
            auto strong = weakThis.get();
            if (!strong)
            {
                return;
            }
            auto sharedResult = std::make_shared<::brink::TileResult>(std::move(result));
            strong->m_dispatcher.TryEnqueue([weakThis, sharedResult]()
            {
                auto self = weakThis.get();
                if (!self || !self->m_canvasReady)
                {
                    return;
                }
                self->m_renderer->OnTileReady(*self->m_graphics, std::move(*sharedResult));
                self->UpdateStatusText();
                self->RequestRender();
            });
        },
        // onSave
        [weakThis](uint64_t docId, ::brink::SaveResult&& result, ::brink::AnnotationSavePayload&& committed)
        {
            auto strong = weakThis.get();
            if (!strong)
            {
                return;
            }
            auto sharedResult = std::make_shared<::brink::SaveResult>(std::move(result));
            auto sharedPayload = std::make_shared<::brink::AnnotationSavePayload>(std::move(committed));
            strong->m_dispatcher.TryEnqueue([weakThis, docId, sharedResult, sharedPayload]()
            {
                auto self = weakThis.get();
                if (!self || docId != self->m_activeDocId)
                {
                    return;
                }
                self->m_saveInProgress = false;
                self->SaveButton().IsEnabled(true);

                if (sharedResult->success)
                {
                    if (!sharedResult->savedAsCopy)
                    {
                        self->m_annotations->MarkSaved(*sharedPayload);
                        self->m_transientStatusSuffix = sharedResult->incremental
                            ? L"Saved"
                            : L"Saved (full)";
                    }
                    else
                    {
                        self->m_transientStatusSuffix = L"Saved copy";
                    }
                }
                else
                {
                    self->m_transientStatusSuffix = L"Save failed: " +
                        std::wstring(winrt::to_hstring(sharedResult->error).c_str());
                }

                self->RefreshUndoDirtyUi();
                self->UpdateStatusText();
            });
        });

    VisibilityChanged([this](IInspectable const&, WindowVisibilityChangedEventArgs const& args)
    {
        if (!m_renderer || !m_renderer->HasDocument())
        {
            return;
        }
        if (!args.Visible())
        {
            // Free GPU tile textures and trim D3D11 driver pool when minimized (0% CPU).
            m_renderer->ReleaseGpuResources();
            if (m_graphics)
            {
                m_graphics->Trim();
            }
        }
        else if (m_canvasReady)
        {
            m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
            UpdateStatusText();
            RequestRender();
        }
    });

    Closed([this](IInspectable const&, WindowEventArgs const&)
    {
        if (m_inkInput)
        {
            m_inkInput->Shutdown();
        }
        if (m_worker)
        {
            m_worker->Shutdown();
        }
        if (m_renderer)
        {
            m_renderer->ReleaseGpuResources();
        }
        if (m_graphics)
        {
            m_graphics->Shutdown();
        }
    });
}

MainWindow::~MainWindow()
{
    if (m_inkInput)
    {
        m_inkInput->Shutdown();
    }
    if (m_worker)
    {
        m_worker->Shutdown();
    }
}

void MainWindow::ConfigureTitleBar()
{
    ExtendsContentIntoTitleBar(true);
    SetTitleBar(AppTitleBar());
}

void MainWindow::OpenFile(const std::wstring& filePath)
{
    if (filePath.empty())
    {
        return;
    }

    if (!m_canvasReady)
    {
        m_pendingOpenPath = filePath;
        return;
    }

    m_activeDocId = m_worker->RequestOpen(filePath);
    DocumentTitleText().Text(L"Opening...");
}

void MainWindow::OnCanvasLoaded(IInspectable const&, RoutedEventArgs const&)
{
    if (m_canvasReady)
    {
        return;
    }

    auto canvas = DocumentCanvas();
    if (!m_graphics->Initialize(canvas))
    {
        GpuBadgeText().Text(L"Failed to initialize Direct2D/D3D11 device.");
        return;
    }

    GpuBadgeText().Text(L"GPU: " + m_graphics->AdapterDescription());

    m_viewport->Initialize(canvas, [this](const ::brink::ViewportState& state, bool settled)
    {
        if (m_inkInput)
        {
            m_inkInput->UpdateViewportState(state);
        }
        const size_t freedBytes = m_renderer->ScheduleVisibleTiles(state, settled);
        if (freedBytes >= 16ull * 1024ull * 1024ull && m_graphics)
        {
            // Release freed D3D11/iGPU driver texture pool back to Windows after big jumps.
            m_graphics->Trim();
        }
        UpdateStatusText();
        RequestRender();
    });

    // Start Thread 3 off-UI-thread independent stylus input (CreateCoreIndependentInputSource).
    auto weakThis = get_weak();
    ::brink::InkInputController::Callbacks inkCallbacks{};
    inkCallbacks.onStrokeStarted = [weakThis]()
    {
        if (auto strong = weakThis.get())
        {
            strong->m_dispatcher.TryEnqueue(
                Microsoft::UI::Dispatching::DispatcherQueuePriority::High,
                [weakThis]()
                {
                    if (auto self = weakThis.get())
                    {
                        self->m_viewport->CancelInertia();
                    }
                });
        }
    };
    inkCallbacks.onAnnotationsChanged = [weakThis]()
    {
        if (auto strong = weakThis.get())
        {
            strong->m_dispatcher.TryEnqueue([weakThis]()
            {
                if (auto self = weakThis.get())
                {
                    self->m_transientStatusSuffix.clear();
                    self->RefreshUndoDirtyUi();
                    self->UpdateStatusText();
                }
            });
        }
    };

    m_inkInput->UpdateToolSettings(m_toolSettings);
    m_inkInput->Initialize(canvas, *m_graphics, *m_renderer, *m_annotations, std::move(inkCallbacks));

    m_canvasReady = true;
    UpdateCanvasSize();
    RequestRender();

    if (!m_pendingOpenPath.empty())
    {
        auto path = std::move(m_pendingOpenPath);
        m_pendingOpenPath.clear();
        OpenFile(path);
    }
}

void MainWindow::OnCanvasSizeChanged(IInspectable const&, SizeChangedEventArgs const&)
{
    UpdateCanvasSize();
}

void MainWindow::OnCanvasCompositionScaleChanged(SwapChainPanel const&, IInspectable const&)
{
    UpdateCanvasSize();
}

void MainWindow::UpdateCanvasSize()
{
    if (!m_canvasReady)
    {
        return;
    }

    auto canvas = DocumentCanvas();
    const float widthDip = static_cast<float>(canvas.ActualWidth());
    const float heightDip = static_cast<float>(canvas.ActualHeight());
    const float dpiScale = std::max(1.0f, canvas.CompositionScaleX());

    if (widthDip <= 0.0f || heightDip <= 0.0f)
    {
        return;
    }

    const uint32_t widthPx = std::max(1u, static_cast<uint32_t>(std::ceil(widthDip * dpiScale)));
    const uint32_t heightPx = std::max(1u, static_cast<uint32_t>(std::ceil(heightDip * dpiScale)));

    m_graphics->Resize(widthPx, heightPx, dpiScale);
    m_viewport->SetViewportSize(widthDip, heightDip, dpiScale);
    if (m_inkInput)
    {
        m_inkInput->UpdateViewportState(m_viewport->State());
    }
    if (m_renderer->HasDocument())
    {
        m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    }
    RequestRender();
}

void MainWindow::OnCanvasPointerPressed(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_inkInput && m_inkInput->HandleUiPointerPressed(DocumentCanvas(), args))
    {
        if (m_viewport)
        {
            m_viewport->CancelInertia();
        }
        return;
    }

    if (m_viewport)
    {
        m_viewport->OnPointerPressed(args);
    }
}

void MainWindow::OnCanvasPointerMoved(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_inkInput)
    {
        m_inkInput->HandleUiPointerMoved(DocumentCanvas(), args);
    }
}

void MainWindow::OnCanvasPointerReleased(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_inkInput)
    {
        m_inkInput->HandleUiPointerReleased(DocumentCanvas(), args);
    }
}

void MainWindow::OnCanvasPointerCaptureLost(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_inkInput)
    {
        m_inkInput->HandleUiPointerCaptureLost(args);
    }
}

void MainWindow::OnCanvasPointerWheelChanged(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_viewport)
    {
        m_viewport->OnPointerWheelChanged(args, DocumentCanvas());
    }
}

void MainWindow::OnOpenClicked(IInspectable const&, RoutedEventArgs const&)
{
    OpenFilePickerAsync();
}

void MainWindow::OnSaveClicked(IInspectable const&, RoutedEventArgs const&)
{
    TriggerSave(false);
}

void MainWindow::SelectTool(::brink::InkTool tool)
{
    m_toolSettings.activeTool = tool;
    if (tool == ::brink::InkTool::Pen)
    {
        m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Pen;
    }
    else if (tool == ::brink::InkTool::Highlighter)
    {
        m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Highlighter;
    }

    if (m_inkInput)
    {
        m_inkInput->UpdateToolSettings(m_toolSettings);
    }
    RefreshToolbarUi();
}

void MainWindow::OnToolSelected(IInspectable const& sender, RoutedEventArgs const&)
{
    if (sender == PanToolButton())
    {
        SelectTool(::brink::InkTool::Pan);
    }
    else if (sender == PenToolButton())
    {
        SelectTool(::brink::InkTool::Pen);
    }
    else if (sender == HighlighterToolButton())
    {
        SelectTool(::brink::InkTool::Highlighter);
    }
    else if (sender == StrokeEraserToolButton())
    {
        SelectTool(::brink::InkTool::WholeStrokeEraser);
    }
    else if (sender == PrecisionEraserToolButton())
    {
        SelectTool(::brink::InkTool::PrecisionEraser);
    }
}

void MainWindow::OnColorSwatchClicked(IInspectable const& sender, RoutedEventArgs const&)
{
    int idx = -1;
    if (sender == Swatch0()) idx = 0;
    else if (sender == Swatch1()) idx = 1;
    else if (sender == Swatch2()) idx = 2;
    else if (sender == Swatch3()) idx = 3;
    else if (sender == Swatch4()) idx = 4;
    else if (sender == Swatch5()) idx = 5;

    if (idx < 0 || idx >= 6)
    {
        return;
    }

    const bool isHighlighter =
        (m_toolSettings.activeTool == ::brink::InkTool::Highlighter) ||
        (m_toolSettings.activeTool == ::brink::InkTool::Pan &&
         m_toolSettings.lastInkKind == ::brink::InkStrokeKind::Highlighter);

    if (isHighlighter)
    {
        m_toolSettings.highlighterColor = kHighlighterColors[static_cast<size_t>(idx)];
    }
    else
    {
        m_toolSettings.penColor = kPenColors[static_cast<size_t>(idx)];
    }

    if (m_inkInput)
    {
        m_inkInput->UpdateToolSettings(m_toolSettings);
    }
    RefreshStylePreview();
    StyleFlyout().Hide();
}

void MainWindow::OnWidthPresetClicked(IInspectable const& sender, RoutedEventArgs const&)
{
    int idx = -1;
    if (sender == WidthPreset0()) idx = 0;
    else if (sender == WidthPreset1()) idx = 1;
    else if (sender == WidthPreset2()) idx = 2;
    else if (sender == WidthPreset3()) idx = 3;

    if (idx < 0 || idx >= 4)
    {
        return;
    }

    if (m_toolSettings.activeTool == ::brink::InkTool::WholeStrokeEraser ||
        m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser)
    {
        m_toolSettings.eraserRadiusPt = kEraserRadiiPt[static_cast<size_t>(idx)];
    }
    else if (m_toolSettings.activeTool == ::brink::InkTool::Highlighter ||
             (m_toolSettings.activeTool == ::brink::InkTool::Pan &&
              m_toolSettings.lastInkKind == ::brink::InkStrokeKind::Highlighter))
    {
        m_toolSettings.highlighterWidthPt = kHighlighterWidthsPt[static_cast<size_t>(idx)];
    }
    else
    {
        m_toolSettings.penWidthPt = kPenWidthsPt[static_cast<size_t>(idx)];
    }

    if (m_inkInput)
    {
        m_inkInput->UpdateToolSettings(m_toolSettings);
    }
    RefreshStylePreview();
    StyleFlyout().Hide();
}

void MainWindow::OnPressureToggled(IInspectable const&, RoutedEventArgs const&)
{
    const auto checked = PressureToggleButton().IsChecked();
    m_toolSettings.pressureSensitive = checked && checked.GetBoolean();
    if (m_inkInput)
    {
        m_inkInput->UpdateToolSettings(m_toolSettings);
    }
}

void MainWindow::OnTouchDrawToggled(IInspectable const&, RoutedEventArgs const&)
{
    const auto checked = TouchDrawToggleButton().IsChecked();
    m_toolSettings.drawWithTouchOrMouse = checked && checked.GetBoolean();
    // If enabling Touch Draw while in Pan mode, switch straight to Pen for immediate feedback.
    if (m_toolSettings.drawWithTouchOrMouse && m_toolSettings.activeTool == ::brink::InkTool::Pan)
    {
        m_toolSettings.activeTool = (m_toolSettings.lastInkKind == ::brink::InkStrokeKind::Highlighter)
            ? ::brink::InkTool::Highlighter
            : ::brink::InkTool::Pen;
    }
    if (m_inkInput)
    {
        m_inkInput->UpdateToolSettings(m_toolSettings);
    }
    RefreshToolbarUi();
}

void MainWindow::OnUndoClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (m_annotations && m_annotations->Undo())
    {
        m_transientStatusSuffix.clear();
        RefreshUndoDirtyUi();
        UpdateStatusText();
        RequestRender();
    }
}

void MainWindow::OnRedoClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (m_annotations && m_annotations->Redo())
    {
        m_transientStatusSuffix.clear();
        RefreshUndoDirtyUi();
        UpdateStatusText();
        RequestRender();
    }
}

void MainWindow::RefreshToolbarUi()
{
    PanToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::Pan);
    PenToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::Pen);
    HighlighterToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::Highlighter);
    StrokeEraserToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::WholeStrokeEraser);
    PrecisionEraserToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser);
    PressureToggleButton().IsChecked(m_toolSettings.pressureSensitive);
    TouchDrawToggleButton().IsChecked(m_toolSettings.drawWithTouchOrMouse);

    RefreshStylePreview();
    RefreshUndoDirtyUi();
}

void MainWindow::RefreshStylePreview()
{
    const bool isEraser =
        m_toolSettings.activeTool == ::brink::InkTool::WholeStrokeEraser ||
        m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser;
    const bool isHighlighter =
        (m_toolSettings.activeTool == ::brink::InkTool::Highlighter) ||
        (m_toolSettings.activeTool == ::brink::InkTool::Pan &&
         m_toolSettings.lastInkKind == ::brink::InkStrokeKind::Highlighter);

    const auto& palette = isHighlighter ? kHighlighterColors : kPenColors;
    SwatchDot0().Fill(SolidColorBrush(ToWinUiColor(palette[0])));
    SwatchDot1().Fill(SolidColorBrush(ToWinUiColor(palette[1])));
    SwatchDot2().Fill(SolidColorBrush(ToWinUiColor(palette[2])));
    SwatchDot3().Fill(SolidColorBrush(ToWinUiColor(palette[3])));
    SwatchDot4().Fill(SolidColorBrush(ToWinUiColor(palette[4])));
    SwatchDot5().Fill(SolidColorBrush(ToWinUiColor(palette[5])));

    wchar_t widthBuf[32]{};
    if (isEraser)
    {
        FlyoutHeaderText().Text(L"Eraser Size");
        StyleColorDot().Fill(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 140, 140, 150)));
        swprintf_s(widthBuf, L"%.0f pt", m_toolSettings.eraserRadiusPt * 2.0f);
    }
    else if (isHighlighter)
    {
        FlyoutHeaderText().Text(L"Highlighter Color");
        StyleColorDot().Fill(SolidColorBrush(ToWinUiColor(m_toolSettings.highlighterColor)));
        swprintf_s(widthBuf, L"%.0f pt", m_toolSettings.highlighterWidthPt);
    }
    else
    {
        FlyoutHeaderText().Text(L"Pen Color");
        StyleColorDot().Fill(SolidColorBrush(ToWinUiColor(m_toolSettings.penColor)));
        swprintf_s(widthBuf, L"%.1f pt", m_toolSettings.penWidthPt);
    }

    StyleWidthText().Text(widthBuf);
}

void MainWindow::RefreshUndoDirtyUi()
{
    if (!m_annotations)
    {
        return;
    }
    UndoButton().IsEnabled(m_annotations->CanUndo());
    RedoButton().IsEnabled(m_annotations->CanRedo());
    UnsavedDot().Visibility(m_annotations->IsDirty() ? Visibility::Visible : Visibility::Collapsed);
}

void MainWindow::TriggerSave(bool forceSaveAsCopy)
{
    if (!m_renderer || !m_renderer->HasDocument() || m_saveInProgress)
    {
        return;
    }

    if (forceSaveAsCopy)
    {
        SaveCopyPickerAsync();
        return;
    }

    if (m_hasDigitalSignatures)
    {
        ShowSignatureSaveDialogAsync();
        return;
    }

    BeginSaveToPath(m_activeFilePath, false);
}

void MainWindow::BeginSaveToPath(const std::wstring& targetPath, bool saveAsCopy)
{
    if (!m_worker || !m_annotations || targetPath.empty() || m_saveInProgress)
    {
        return;
    }

    m_saveInProgress = true;
    SaveButton().IsEnabled(false);
    m_transientStatusSuffix = L"Saving...";
    UpdateStatusText();

    ::brink::SaveRequest req{};
    req.targetPath = targetPath;
    req.saveAsCopy = saveAsCopy;
    if (saveAsCopy)
    {
        // Save a Copy writes all currently live strokes onto the copy without altering committed delta.
        req.payload = m_annotations->BuildSavePayload();
        req.payload.strokesToAdd = m_annotations->GetAllStrokesSnapshot();
        req.payload.annotNamesToDelete.clear();
    }
    else
    {
        req.payload = m_annotations->BuildSavePayload();
    }

    m_worker->RequestSave(m_activeDocId, std::move(req));
}

winrt::fire_and_forget MainWindow::ShowSignatureSaveDialogAsync()
{
    auto weakThis = get_weak();

    ContentDialog dlg;
    dlg.XamlRoot(RootGrid().XamlRoot());
    dlg.Title(box_value(L"Digitally Signed PDF"));
    dlg.Content(box_value(
        L"This PDF contains a digital signature (/Sig). Saving edits directly into this file "
        L"may invalidate existing signatures. Would you like to save a copy instead?"));
    dlg.PrimaryButtonText(L"Save a Copy");
    dlg.SecondaryButtonText(L"Save Anyway");
    dlg.CloseButtonText(L"Cancel");
    dlg.DefaultButton(ContentDialogButton::Primary);

    const auto result = co_await dlg.ShowAsync();
    auto self = weakThis.get();
    if (!self)
    {
        co_return;
    }

    if (result == ContentDialogResult::Primary)
    {
        self->SaveCopyPickerAsync();
    }
    else if (result == ContentDialogResult::Secondary)
    {
        self->BeginSaveToPath(self->m_activeFilePath, false);
    }
}

winrt::fire_and_forget MainWindow::SaveCopyPickerAsync()
{
    auto weakThis = get_weak();

    Windows::Storage::Pickers::FileSavePicker picker;
    picker.SuggestedStartLocation(Windows::Storage::Pickers::PickerLocationId::DocumentsLibrary);
    auto pdfExts = single_threaded_vector<hstring>({ L".pdf" });
    picker.FileTypeChoices().Insert(L"PDF Document", pdfExts);

    std::filesystem::path orig(m_activeFilePath);
    const std::wstring suggestedName = orig.stem().wstring() + L" - Annotated";
    picker.SuggestedFileName(suggestedName);

    HWND hwnd = nullptr;
    if (auto windowNative = this->try_as<IWindowNative>())
    {
        windowNative->get_WindowHandle(&hwnd);
    }
    if (hwnd)
    {
        picker.as<IInitializeWithWindow>()->Initialize(hwnd);
    }

    auto file = co_await picker.PickSaveFileAsync();
    if (file)
    {
        if (auto strong = weakThis.get())
        {
            strong->BeginSaveToPath(file.Path().c_str(), true);
        }
    }
}

winrt::fire_and_forget MainWindow::OpenFilePickerAsync()
{
    auto weakThis = get_weak();

    Windows::Storage::Pickers::FileOpenPicker picker;
    picker.FileTypeFilter().Append(L".pdf");
    picker.SuggestedStartLocation(Windows::Storage::Pickers::PickerLocationId::DocumentsLibrary);

    HWND hwnd = nullptr;
    if (auto windowNative = this->try_as<IWindowNative>())
    {
        windowNative->get_WindowHandle(&hwnd);
    }
    if (hwnd)
    {
        picker.as<IInitializeWithWindow>()->Initialize(hwnd);
    }

    auto file = co_await picker.PickSingleFileAsync();
    if (file)
    {
        if (auto strong = weakThis.get())
        {
            strong->OpenFile(file.Path().c_str());
        }
    }
}

void MainWindow::OnRootDragOver(IInspectable const&, DragEventArgs const& args)
{
    args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Copy);
}

void MainWindow::OnRootDrop(IInspectable const&, DragEventArgs const& args)
{
    auto weakThis = get_weak();
    auto dataView = args.DataView();
    if (!dataView.Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems()))
    {
        return;
    }

    [](winrt::weak_ref<MainWindow> weak, Windows::ApplicationModel::DataTransfer::DataPackageView view) -> winrt::fire_and_forget
    {
        auto items = co_await view.GetStorageItemsAsync();
        for (auto const& item : items)
        {
            if (auto file = item.try_as<Windows::Storage::StorageFile>())
            {
                std::wstring path = file.Path().c_str();
                if (path.size() >= 4)
                {
                    if (auto strong = weak.get())
                    {
                        strong->OpenFile(path);
                        break;
                    }
                }
            }
        }
    }(weakThis, dataView);
}

void MainWindow::OnRootKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
{
    const auto ctrlState = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Control);
    const bool ctrlDown = (ctrlState & Windows::UI::Core::CoreVirtualKeyStates::Down) ==
                          Windows::UI::Core::CoreVirtualKeyStates::Down;
    const auto shiftState = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift);
    const bool shiftDown = (shiftState & Windows::UI::Core::CoreVirtualKeyStates::Down) ==
                           Windows::UI::Core::CoreVirtualKeyStates::Down;

    const auto key = args.Key();
    if (ctrlDown && key == VirtualKey::O)
    {
        OpenFilePickerAsync();
        args.Handled(true);
        return;
    }

    if (!m_renderer->HasDocument())
    {
        return;
    }

    if (ctrlDown && key == VirtualKey::S)
    {
        TriggerSave(shiftDown);
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::Z)
    {
        if (shiftDown)
        {
            OnRedoClicked(nullptr, nullptr);
        }
        else
        {
            OnUndoClicked(nullptr, nullptr);
        }
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::Y)
    {
        OnRedoClicked(nullptr, nullptr);
        args.Handled(true);
        return;
    }

    // Tool hotkeys when Ctrl is not pressed
    if (!ctrlDown)
    {
        if (key == VirtualKey::Escape)
        {
            SelectTool(::brink::InkTool::Pan);
            args.Handled(true);
            return;
        }
        if (key == VirtualKey::P)
        {
            SelectTool(::brink::InkTool::Pen);
            args.Handled(true);
            return;
        }
        if (key == VirtualKey::H)
        {
            SelectTool(::brink::InkTool::Highlighter);
            args.Handled(true);
            return;
        }
        if (key == VirtualKey::E)
        {
            SelectTool(shiftDown ? ::brink::InkTool::PrecisionEraser : ::brink::InkTool::WholeStrokeEraser);
            args.Handled(true);
            return;
        }
    }

    const auto& vp = m_viewport->State();
    const float centerX = vp.viewportWidthDip * 0.5f;
    const float centerY = vp.viewportHeightDip * 0.5f;

    if (ctrlDown && (key == VirtualKey::Add || static_cast<int>(key) == 187))
    {
        m_viewport->ZoomAroundPoint(vp.zoom * 1.2f, centerX, centerY);
        args.Handled(true);
    }
    else if (ctrlDown && (key == VirtualKey::Subtract || static_cast<int>(key) == 189))
    {
        m_viewport->ZoomAroundPoint(vp.zoom / 1.2f, centerX, centerY);
        args.Handled(true);
    }
    else if (ctrlDown && (key == VirtualKey::Number0 || key == VirtualKey::NumberPad0))
    {
        const float fitZoom = m_renderer->FitWidthZoom(vp.viewportWidthDip);
        m_viewport->ZoomAroundPoint(fitZoom, centerX, centerY);
        args.Handled(true);
    }
    else if (key == VirtualKey::PageDown || key == VirtualKey::Space)
    {
        m_viewport->ScrollBy(0.0f, vp.viewportHeightDip * 0.85f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::PageUp)
    {
        m_viewport->ScrollBy(0.0f, -vp.viewportHeightDip * 0.85f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::Home)
    {
        m_viewport->ScrollToY(0.0f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::End)
    {
        const float maxY = std::max(0.0f, m_renderer->ContentHeightPt() * vp.zoom - vp.viewportHeightDip);
        m_viewport->ScrollToY(maxY, true);
        args.Handled(true);
    }
}

void MainWindow::RequestRender()
{
    if (!m_canvasReady)
    {
        return;
    }

    bool expected = false;
    if (!m_renderScheduled.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return;
    }

    auto weakThis = get_weak();
    m_dispatcher.TryEnqueue(
        Microsoft::UI::Dispatching::DispatcherQueuePriority::High,
        [weakThis]()
        {
            if (auto strong = weakThis.get())
            {
                strong->m_renderScheduled.store(false, std::memory_order_release);
                strong->RenderFrame();
            }
        });
}

void MainWindow::RenderFrame()
{
    if (!m_canvasReady || !m_graphics->IsReady())
    {
        return;
    }
    m_renderer->Render(*m_graphics, m_viewport->State());
}

void MainWindow::UpdateStatusText()
{
    if (!m_renderer || !m_renderer->HasDocument())
    {
        if (m_lastStatusTotal != 0)
        {
            m_lastStatusPage = 0;
            m_lastStatusTotal = 0;
            m_lastStatusZoomPct = -1;
            m_lastStatusCacheTenthsMb = -1;
            m_lastStatusSuffix.clear();
            StatusText().Text(L"");
        }
        return;
    }

    const auto& vp = m_viewport->State();
    const uint32_t curPage = m_renderer->CurrentPageIndex(vp) + 1;
    const uint32_t totalPages = m_renderer->PageCount();
    const int zoomPct = static_cast<int>(std::lround((vp.zoom / 1.333333f) * 100.0f));
    const int cacheTenthsMb = static_cast<int>(std::lround(
        (static_cast<double>(m_renderer->GpuCacheBytes()) / (1024.0 * 1024.0)) * 10.0));

    if (curPage == m_lastStatusPage &&
        totalPages == m_lastStatusTotal &&
        zoomPct == m_lastStatusZoomPct &&
        cacheTenthsMb == m_lastStatusCacheTenthsMb &&
        m_transientStatusSuffix == m_lastStatusSuffix)
    {
        return;
    }

    m_lastStatusPage = curPage;
    m_lastStatusTotal = totalPages;
    m_lastStatusZoomPct = zoomPct;
    m_lastStatusCacheTenthsMb = cacheTenthsMb;
    m_lastStatusSuffix = m_transientStatusSuffix;

    wchar_t buf[256]{};
    if (m_transientStatusSuffix.empty())
    {
        swprintf_s(buf, L"Page %u / %u  •  %d%%  •  GPU %.1f MB",
            curPage, totalPages, zoomPct, static_cast<double>(cacheTenthsMb) / 10.0);
    }
    else
    {
        swprintf_s(buf, L"%s  •  Page %u / %u  •  %d%%  •  GPU %.1f MB",
            m_transientStatusSuffix.c_str(), curPage, totalPages, zoomPct, static_cast<double>(cacheTenthsMb) / 10.0);
    }
    StatusText().Text(buf);
}

} // namespace winrt::brink::implementation
