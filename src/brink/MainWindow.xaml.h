#pragma once

#include "MainWindow.g.h"
#include "Graphics\GraphicsDevice.h"
#include "Graphics\TileRenderer.h"
#include "Ink\InkInputController.h"
#include "Viewport\ViewportController.h"
#include "AnnotationStore.h"
#include "DocumentWorker.h"

#include <atomic>
#include <memory>
#include <string>

namespace winrt::brink::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();
        ~MainWindow();

        void OpenFile(const std::wstring& filePath);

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

        void OnOpenClicked(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

        void OnSaveClicked(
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
        void ConfigureTitleBar();
        void UpdateCanvasSize();
        void RequestRender();
        void RenderFrame();
        void UpdateStatusText();
        void SelectTool(::brink::InkTool tool);
        void RefreshToolbarUi();
        void RefreshStylePreview();
        void RefreshUndoDirtyUi();
        void TriggerSave(bool forceSaveAsCopy);
        void BeginSaveToPath(const std::wstring& targetPath, bool saveAsCopy);
        winrt::fire_and_forget OpenFilePickerAsync();
        winrt::fire_and_forget SaveCopyPickerAsync();
        winrt::fire_and_forget ShowSignatureSaveDialogAsync();

        winrt::Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        std::unique_ptr<::brink::DocumentWorker> m_worker;
        std::unique_ptr<::brink::GraphicsDevice> m_graphics;
        std::unique_ptr<::brink::AnnotationStore> m_annotations;
        std::unique_ptr<::brink::TileRenderer> m_renderer;
        std::unique_ptr<::brink::ViewportController> m_viewport;
        std::unique_ptr<::brink::InkInputController> m_inkInput;

        ::brink::InkToolSettings m_toolSettings{};

        uint64_t m_activeDocId = 0;
        std::wstring m_activeFilePath;
        bool m_hasDigitalSignatures = false;
        bool m_saveInProgress = false;
        std::wstring m_transientStatusSuffix;

        std::atomic<bool> m_renderScheduled{ false };
        bool m_canvasReady = false;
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
