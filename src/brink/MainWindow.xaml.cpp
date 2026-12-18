#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "MuPdfEngine.h"

#include <winrt/Windows.ApplicationModel.DataTransfer.h>

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Input;
using namespace winrt::Windows::System;

namespace winrt::brink::implementation
{

MainWindow::MainWindow()
{
    InitializeComponent();
    m_dispatcher = DispatcherQueue();
    ConfigureTitleBar();

    m_worker = std::make_unique<::brink::DocumentWorker>(std::make_unique<::brink::MuPdfEngine>());
    m_graphics = std::make_unique<::brink::GraphicsDevice>();
    m_renderer = std::make_unique<::brink::TileRenderer>(*m_worker);
    m_viewport = std::make_unique<::brink::ViewportController>();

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
                self->m_renderer->ScheduleVisibleTiles(self->m_viewport->State(), true);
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
        const size_t freedBytes = m_renderer->ScheduleVisibleTiles(state, settled);
        if (freedBytes >= 16ull * 1024ull * 1024ull && m_graphics)
        {
            // Release freed D3D11/iGPU driver texture pool back to Windows after big jumps.
            m_graphics->Trim();
        }
        UpdateStatusText();
        RequestRender();
    });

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
    if (m_renderer->HasDocument())
    {
        m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    }
    RequestRender();
}

void MainWindow::OnCanvasPointerPressed(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_viewport)
    {
        m_viewport->OnPointerPressed(args);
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

winrt::fire_and_forget MainWindow::OpenFilePickerAsync()
{
    auto weakThis = get_weak();

    Windows::Storage::Pickers::FileOpenPicker picker;
    picker.FileTypeFilter().Append(L".pdf");
    picker.SuggestedStartLocation(Windows::Storage::Pickers::PickerLocationId::DocumentsLibrary);

    // Initialize picker with the WinUI 3 window HWND.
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
        cacheTenthsMb == m_lastStatusCacheTenthsMb)
    {
        return;
    }

    m_lastStatusPage = curPage;
    m_lastStatusTotal = totalPages;
    m_lastStatusZoomPct = zoomPct;
    m_lastStatusCacheTenthsMb = cacheTenthsMb;

    wchar_t buf[128]{};
    swprintf_s(buf, L"Page %u / %u  •  %d%%  •  GPU %.1f MB",
        curPage, totalPages, zoomPct, static_cast<double>(cacheTenthsMb) / 10.0);
    StatusText().Text(buf);
}

} // namespace winrt::brink::implementation
