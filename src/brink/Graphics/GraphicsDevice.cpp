#include "pch.h"
#include "GraphicsDevice.h"

namespace brink
{

GraphicsDevice::~GraphicsDevice() { Shutdown(); }

bool GraphicsDevice::Initialize(winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel)
{
    std::lock_guard lock(m_renderMutex);
    m_panel = panel;
    return CreateDeviceResources() && CreateSwapChain(16, 16, 1.0f);
}

bool GraphicsDevice::InitializeShared(winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel, GraphicsDevice& primary)
{
    std::lock_guard lock(m_renderMutex);
    ScopedRenderLock pl(primary);
    if (!primary.m_d3dDevice || !primary.m_d2dDevice || !primary.m_dxgiFactory)
        return Initialize(panel);
    m_panel = panel;
    m_dxgiFactory = primary.m_dxgiFactory;
    m_d3dDevice = primary.m_d3dDevice;
    m_d3dContext = primary.m_d3dContext;
    m_d2dFactory = primary.m_d2dFactory;
    m_d2dMultithread = primary.m_d2dMultithread;
    m_d2dDevice = primary.m_d2dDevice;
    if (FAILED(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_ENABLE_MULTITHREADED_OPTIMIZATIONS, m_d2dContext.put())))
        return false;
    m_d2dContext->SetUnitMode(D2D1_UNIT_MODE_DIPS);
    ++m_deviceGeneration;
    return CreateSwapChain(16, 16, 1.0f);
}

void GraphicsDevice::Trim()
{
    ScopedRenderLock lock(*this);
    if (m_d3dContext) { m_d3dContext->ClearState(); m_d3dContext->Flush(); }
    if (!m_d3dDevice) return;
    winrt::com_ptr<IDXGIDevice3> dev3;
    if (SUCCEEDED(m_d3dDevice->QueryInterface(IID_PPV_ARGS(dev3.put())))) dev3->Trim();
}

void GraphicsDevice::Shutdown()
{
    std::lock_guard lock(m_renderMutex);
    if (m_d2dContext) m_d2dContext->SetTarget(nullptr);
    m_targetBitmap = nullptr;
    if (m_frameLatencyWaitable) { CloseHandle(m_frameLatencyWaitable); m_frameLatencyWaitable = nullptr; }
    if (m_panel) { try { m_panel.as<ISwapChainPanelNative>()->SetSwapChain(nullptr); } catch (...) {} }
    m_swapChain = nullptr; m_d2dContext = nullptr;
    if (m_d3dContext) { m_d3dContext->Flush(); }
    if (m_d3dDevice)
    {
        winrt::com_ptr<IDXGIDevice3> dev3;
        if (SUCCEEDED(m_d3dDevice->QueryInterface(IID_PPV_ARGS(dev3.put())))) dev3->Trim();
    }
    m_d2dDevice = nullptr; m_d2dMultithread = nullptr; m_d2dFactory = nullptr;
    m_d3dContext = nullptr; m_d3dDevice = nullptr; m_dxgiFactory = nullptr; m_panel = nullptr;
}

bool GraphicsDevice::CreateDeviceResources()
{
    UINT dxgiFlags = 0;
#ifdef _DEBUG
    dxgiFlags |= DXGI_CREATE_FACTORY_DEBUG;
#endif
    if (FAILED(CreateDXGIFactory2(dxgiFlags, IID_PPV_ARGS(m_dxgiFactory.put()))) &&
        FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(m_dxgiFactory.put()))))
        return false;

    winrt::com_ptr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(m_dxgiFactory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(adapter.put()))); ++i)
    {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) break;
        adapter = nullptr;
    }

    static constexpr D3D_FEATURE_LEVEL kLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    UINT d3dFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
    d3dFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    auto tryD3D = [&](IDXGIAdapter* a, D3D_DRIVER_TYPE dt, UINT f) {
        return D3D11CreateDevice(a, dt, nullptr, f, kLevels, ARRAYSIZE(kLevels), D3D11_SDK_VERSION,
            m_d3dDevice.put(), nullptr, m_d3dContext.put());
    };

    HRESULT hr = adapter ? tryD3D(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, d3dFlags)
                         : tryD3D(nullptr, D3D_DRIVER_TYPE_HARDWARE, d3dFlags);
#ifdef _DEBUG
    if (FAILED(hr) && adapter) hr = tryD3D(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
#endif
    if (FAILED(hr)) hr = tryD3D(nullptr, D3D_DRIVER_TYPE_WARP, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
    if (FAILED(hr)) return false;

    D2D1_FACTORY_OPTIONS opts{};
#ifdef _DEBUG
    opts.debugLevel = D2D1_DEBUG_LEVEL_WARNING;
#endif
    winrt::com_ptr<IDXGIDevice> dxgiDev;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory4), &opts, m_d2dFactory.put_void())) ||
        FAILED(m_d3dDevice->QueryInterface(IID_PPV_ARGS(dxgiDev.put()))) ||
        FAILED(m_d2dFactory->CreateDevice(dxgiDev.get(), m_d2dDevice.put())) ||
        FAILED(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_ENABLE_MULTITHREADED_OPTIMIZATIONS, m_d2dContext.put())))
        return false;

    m_d2dFactory->QueryInterface(IID_PPV_ARGS(m_d2dMultithread.put()));
    m_d2dContext->SetUnitMode(D2D1_UNIT_MODE_DIPS);
    ++m_deviceGeneration;
    return true;
}

bool GraphicsDevice::CreateSwapChain(uint32_t widthPx, uint32_t heightPx, float dpiScale)
{
    m_widthPx = std::max(1u, widthPx);
    m_heightPx = std::max(1u, heightPx);
    m_dpiScale = std::max(0.5f, dpiScale);

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = m_widthPx; desc.Height = m_heightPx;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    winrt::com_ptr<IDXGISwapChain1> sc1;
    if (FAILED(m_dxgiFactory->CreateSwapChainForComposition(m_d3dDevice.get(), &desc, nullptr, sc1.put())) ||
        FAILED(sc1->QueryInterface(IID_PPV_ARGS(m_swapChain.put()))))
        return false;

    m_swapChain->SetMaximumFrameLatency(1);
    m_frameLatencyWaitable = m_swapChain->GetFrameLatencyWaitableObject();
    if (FAILED(m_panel.as<ISwapChainPanelNative>()->SetSwapChain(m_swapChain.get()))) return false;

    ApplySwapChainTransform(m_dpiScale);
    return BindBackBuffer();
}

bool GraphicsDevice::RecreateDevice(uint32_t w, uint32_t h, float s)
{
    auto panel = m_panel;
    Shutdown();
    return panel && Initialize(panel) && Resize(w, h, s);
}

bool GraphicsDevice::Resize(uint32_t widthPx, uint32_t heightPx, float dpiScale)
{
    ScopedRenderLock lock(*this);
    widthPx = std::max(1u, widthPx); heightPx = std::max(1u, heightPx); dpiScale = std::max(0.5f, dpiScale);
    if (!m_swapChain) return CreateSwapChain(widthPx, heightPx, dpiScale);
    if (widthPx == m_widthPx && heightPx == m_heightPx && std::abs(dpiScale - m_dpiScale) < 0.001f) return true;

    m_d2dContext->SetTarget(nullptr);
    m_targetBitmap = nullptr;
    m_d3dContext->Flush();

    HRESULT hr = m_swapChain->ResizeBuffers(2, widthPx, heightPx, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) return RecreateDevice(widthPx, heightPx, dpiScale);
    if (FAILED(hr)) return false;

    m_widthPx = widthPx; m_heightPx = heightPx; m_dpiScale = dpiScale;
    ApplySwapChainTransform(m_dpiScale);
    return BindBackBuffer();
}

void GraphicsDevice::ApplySwapChainTransform(float dpiScale)
{
    if (!m_swapChain) return;
    DXGI_MATRIX_3X2_F t{};
    t._11 = t._22 = 1.0f / dpiScale;
    m_swapChain->SetMatrixTransform(&t);
}

bool GraphicsDevice::BindBackBuffer()
{
    winrt::com_ptr<IDXGISurface> bb;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(bb.put())))) return false;
    const float dpi = 96.0f * m_dpiScale;
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
    if (FAILED(m_d2dContext->CreateBitmapFromDxgiSurface(bb.get(), &props, m_targetBitmap.put()))) return false;
    m_d2dContext->SetDpi(dpi, dpi);
    m_d2dContext->SetTarget(m_targetBitmap.get());
    return true;
}

bool GraphicsDevice::BeginDraw()
{
    std::lock_guard lock(m_renderMutex);
    if (!IsReady()) return false;
    if (m_frameLatencyWaitable) WaitForSingleObjectEx(m_frameLatencyWaitable, 16, TRUE);
    m_d2dContext->BeginDraw();
    return true;
}

bool GraphicsDevice::EndDrawAndPresent()
{
    std::lock_guard lock(m_renderMutex);
    if (!IsReady()) return false;
    HRESULT hr = m_d2dContext->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) { RecreateDevice(m_widthPx, m_heightPx, m_dpiScale); return false; }

    DXGI_PRESENT_PARAMETERS params{};
    hr = m_swapChain->Present1(1, 0, &params);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) { RecreateDevice(m_widthPx, m_heightPx, m_dpiScale); return false; }
    return SUCCEEDED(hr);
}

} // namespace brink
