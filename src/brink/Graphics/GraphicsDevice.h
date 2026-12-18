#pragma once

#include <d3d11_4.h>
#include <d2d1_3.h>
#include <dxgi1_6.h>
#include <dwrite_3.h>
#include <winrt/base.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <mutex>
#include <string>

namespace brink
{

// Owns D3D11 + Direct2D 1.3 device resources and a waitable flip-model DXGI swap chain
// bound to a WinUI 3 SwapChainPanel. Explicitly prefers the low-power integrated GPU (iGPU).
// Coordinates safe multi-threaded access between UI tile frames and Thread 3 wet ink.
class GraphicsDevice
{
public:
    // RAII lock serializing D2D/DXGI rendering across UI thread and Thread 3 wet-ink thread.
    class ScopedRenderLock
    {
    public:
        explicit ScopedRenderLock(GraphicsDevice& gfx) noexcept
            : m_lock(gfx.m_renderMutex)
            , m_mt(gfx.m_d2dMultithread)
        {
            if (m_mt)
            {
                m_mt->Enter();
            }
        }
        ~ScopedRenderLock() noexcept
        {
            if (m_mt)
            {
                m_mt->Leave();
            }
        }
        ScopedRenderLock(const ScopedRenderLock&) = delete;
        ScopedRenderLock& operator=(const ScopedRenderLock&) = delete;

    private:
        std::unique_lock<std::recursive_mutex> m_lock;
        winrt::com_ptr<ID2D1Multithread> m_mt;
    };

    GraphicsDevice() = default;
    ~GraphicsDevice();

    GraphicsDevice(const GraphicsDevice&) = delete;
    GraphicsDevice& operator=(const GraphicsDevice&) = delete;

    bool Initialize(winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel);
    bool Resize(uint32_t widthPx, uint32_t heightPx, float dpiScale);
    void Trim();
    void Shutdown();

    bool IsReady() const noexcept { return m_swapChain != nullptr && m_d2dContext != nullptr; }

    // Event-driven frame presentation. Only called when content is dirty.
    // Callers should hold ScopedRenderLock across BeginDraw .. EndDrawAndPresent.
    bool BeginDraw();
    bool EndDrawAndPresent();

    ID2D1DeviceContext3* D2DContext() const noexcept { return m_d2dContext.get(); }
    ID2D1Bitmap1* TargetBitmap() const noexcept { return m_targetBitmap.get(); }
    IDWriteFactory* DWriteFactory() const noexcept { return m_dwriteFactory.get(); }
    ID3D11Device* D3DDevice() const noexcept { return m_d3dDevice.get(); }

    uint32_t WidthPx() const noexcept { return m_widthPx; }
    uint32_t HeightPx() const noexcept { return m_heightPx; }
    float DpiScale() const noexcept { return m_dpiScale; }
    uint64_t DeviceGeneration() const noexcept { return m_deviceGeneration; }
    std::wstring AdapterDescription() const { return m_adapterDesc; }

private:
    bool CreateDeviceResources();
    bool CreateSwapChain(uint32_t widthPx, uint32_t heightPx, float dpiScale);
    bool BindBackBuffer();
    void ApplySwapChainTransform(float dpiScale);

    mutable std::recursive_mutex m_renderMutex;

    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel m_panel{ nullptr };

    winrt::com_ptr<IDXGIFactory6> m_dxgiFactory;
    winrt::com_ptr<ID3D11Device> m_d3dDevice;
    winrt::com_ptr<ID3D11DeviceContext> m_d3dContext;
    winrt::com_ptr<ID2D1Factory4> m_d2dFactory;
    winrt::com_ptr<ID2D1Multithread> m_d2dMultithread;
    winrt::com_ptr<ID2D1Device3> m_d2dDevice;
    winrt::com_ptr<ID2D1DeviceContext3> m_d2dContext;
    winrt::com_ptr<IDWriteFactory> m_dwriteFactory;

    winrt::com_ptr<IDXGISwapChain3> m_swapChain;
    winrt::com_ptr<ID2D1Bitmap1> m_targetBitmap;
    HANDLE m_frameLatencyWaitable = nullptr;

    uint32_t m_widthPx = 0;
    uint32_t m_heightPx = 0;
    float m_dpiScale = 1.0f;
    uint64_t m_deviceGeneration = 0;
    std::wstring m_adapterDesc;
};

} // namespace brink
