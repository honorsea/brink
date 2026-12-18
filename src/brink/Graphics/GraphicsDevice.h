#pragma once

#include <d3d11_4.h>
#include <d2d1_3.h>
#include <dxgi1_6.h>
#include <dwrite_3.h>
#include <winrt/base.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <string>

namespace brink
{

// Owns D3D11 + Direct2D 1.3 device resources and a waitable flip-model DXGI swap chain
// bound to a WinUI 3 SwapChainPanel. Explicitly prefers the low-power integrated GPU (iGPU).
class GraphicsDevice
{
public:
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
    bool BeginDraw();
    bool EndDrawAndPresent();

    ID2D1DeviceContext3* D2DContext() const noexcept { return m_d2dContext.get(); }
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

    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel m_panel{ nullptr };

    winrt::com_ptr<IDXGIFactory6> m_dxgiFactory;
    winrt::com_ptr<ID3D11Device> m_d3dDevice;
    winrt::com_ptr<ID3D11DeviceContext> m_d3dContext;
    winrt::com_ptr<ID2D1Factory4> m_d2dFactory;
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
