#include "pch.h"
#include "GraphicsDevice.h"

namespace brink
{

GraphicsDevice::~GraphicsDevice()
{
    Shutdown();
}

bool GraphicsDevice::Initialize(winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel)
{
    std::lock_guard lock(m_renderMutex);
    m_panel = panel;
    if (!CreateDeviceResources())
    {
        return false;
    }

    // Create an initial small swap chain; Resize() will size it accurately once layout completes.
    return CreateSwapChain(16, 16, 1.0f);
}

void GraphicsDevice::Trim()
{
    ScopedRenderLock lock(*this);
    if (!m_d3dDevice)
    {
        return;
    }

    winrt::com_ptr<IDXGIDevice3> dxgiDevice3;
    if (SUCCEEDED(m_d3dDevice->QueryInterface(IID_PPV_ARGS(dxgiDevice3.put()))))
    {
        dxgiDevice3->Trim();
    }
}

void GraphicsDevice::Shutdown()
{
    std::lock_guard lock(m_renderMutex);
    if (m_d2dContext)
    {
        m_d2dContext->SetTarget(nullptr);
    }
    m_targetBitmap = nullptr;
    if (m_frameLatencyWaitable)
    {
        CloseHandle(m_frameLatencyWaitable);
        m_frameLatencyWaitable = nullptr;
    }
    m_swapChain = nullptr;
    m_d2dContext = nullptr;
    m_d2dDevice = nullptr;
    m_d2dMultithread = nullptr;
    m_d2dFactory = nullptr;
    m_dwriteFactory = nullptr;
    m_d3dContext = nullptr;
    m_d3dDevice = nullptr;
    m_dxgiFactory = nullptr;
    m_panel = nullptr;
}

bool GraphicsDevice::CreateDeviceResources()
{
    UINT dxgiFlags = 0;
#ifdef _DEBUG
    dxgiFlags |= DXGI_CREATE_FACTORY_DEBUG;
#endif
    HRESULT hr = CreateDXGIFactory2(dxgiFlags, IID_PPV_ARGS(m_dxgiFactory.put()));
    if (FAILED(hr))
    {
        hr = CreateDXGIFactory2(0, IID_PPV_ARGS(m_dxgiFactory.put()));
        if (FAILED(hr))
        {
            return false;
        }
    }

    // Explicitly prefer the low-power integrated GPU (iGPU) on hybrid-graphics laptops.
    winrt::com_ptr<IDXGIAdapter1> selectedAdapter;
    for (UINT i = 0;
         SUCCEEDED(m_dxgiFactory->EnumAdapterByGpuPreference(
             i, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(selectedAdapter.put())));
         ++i)
    {
        DXGI_ADAPTER_DESC1 desc{};
        selectedAdapter->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0)
        {
            m_adapterDesc = desc.Description;
            break;
        }
        selectedAdapter = nullptr;
    }

    UINT creationFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
    creationFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    static constexpr D3D_FEATURE_LEVEL kFeatureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0
    };

    auto tryCreateD3D = [&](IDXGIAdapter* adapter, D3D_DRIVER_TYPE driverType, UINT flags) -> HRESULT
    {
        return D3D11CreateDevice(
            adapter,
            driverType,
            nullptr,
            flags,
            kFeatureLevels,
            ARRAYSIZE(kFeatureLevels),
            D3D11_SDK_VERSION,
            m_d3dDevice.put(),
            nullptr,
            m_d3dContext.put());
    };

    if (selectedAdapter)
    {
        hr = tryCreateD3D(selectedAdapter.get(), D3D_DRIVER_TYPE_UNKNOWN, creationFlags);
#ifdef _DEBUG
        if (FAILED(hr))
        {
            hr = tryCreateD3D(selectedAdapter.get(), D3D_DRIVER_TYPE_UNKNOWN, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
        }
#endif
    }
    else
    {
        hr = tryCreateD3D(nullptr, D3D_DRIVER_TYPE_HARDWARE, creationFlags);
    }

    if (FAILED(hr))
    {
        // Final fallback to WARP if no hardware adapter is available.
        hr = tryCreateD3D(nullptr, D3D_DRIVER_TYPE_WARP, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
        if (FAILED(hr))
        {
            return false;
        }
        m_adapterDesc = L"Microsoft Basic Render Driver (WARP)";
    }

    D2D1_FACTORY_OPTIONS d2dOptions{};
#ifdef _DEBUG
    d2dOptions.debugLevel = D2D1_DEBUG_LEVEL_WARNING;
#endif
    hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_MULTI_THREADED,
        __uuidof(ID2D1Factory4),
        &d2dOptions,
        m_d2dFactory.put_void());
    if (FAILED(hr))
    {
        return false;
    }

    m_d2dFactory->QueryInterface(IID_PPV_ARGS(m_d2dMultithread.put()));

    winrt::com_ptr<IDXGIDevice> dxgiDevice;
    hr = m_d3dDevice->QueryInterface(IID_PPV_ARGS(dxgiDevice.put()));
    if (FAILED(hr))
    {
        return false;
    }

    hr = m_d2dFactory->CreateDevice(dxgiDevice.get(), m_d2dDevice.put());
    if (FAILED(hr))
    {
        return false;
    }

    hr = m_d2dDevice->CreateDeviceContext(
        D2D1_DEVICE_CONTEXT_OPTIONS_ENABLE_MULTITHREADED_OPTIMIZATIONS,
        m_d2dContext.put());
    if (FAILED(hr))
    {
        return false;
    }

    // Use pixel-aligned DIP coordinates scaled by DPI.
    m_d2dContext->SetUnitMode(D2D1_UNIT_MODE_DIPS);

    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(m_dwriteFactory.put()));
    if (FAILED(hr))
    {
        return false;
    }

    ++m_deviceGeneration;
    return true;
}

bool GraphicsDevice::CreateSwapChain(uint32_t widthPx, uint32_t heightPx, float dpiScale)
{
    m_widthPx = std::max(1u, widthPx);
    m_heightPx = std::max(1u, heightPx);
    m_dpiScale = std::max(0.5f, dpiScale);

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = m_widthPx;
    desc.Height = m_heightPx;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    winrt::com_ptr<IDXGISwapChain1> swapChain1;
    HRESULT hr = m_dxgiFactory->CreateSwapChainForComposition(
        m_d3dDevice.get(),
        &desc,
        nullptr,
        swapChain1.put());
    if (FAILED(hr))
    {
        return false;
    }

    hr = swapChain1->QueryInterface(IID_PPV_ARGS(m_swapChain.put()));
    if (FAILED(hr))
    {
        return false;
    }

    // Minimize input-to-photon latency.
    m_swapChain->SetMaximumFrameLatency(1);
    m_frameLatencyWaitable = m_swapChain->GetFrameLatencyWaitableObject();

    // Attach to the WinUI 3 SwapChainPanel.
    auto panelNative = m_panel.as<ISwapChainPanelNative>();
    hr = panelNative->SetSwapChain(m_swapChain.get());
    if (FAILED(hr))
    {
        return false;
    }

    ApplySwapChainTransform(m_dpiScale);
    return BindBackBuffer();
}

bool GraphicsDevice::Resize(uint32_t widthPx, uint32_t heightPx, float dpiScale)
{
    ScopedRenderLock lock(*this);
    widthPx = std::max(1u, widthPx);
    heightPx = std::max(1u, heightPx);
    dpiScale = std::max(0.5f, dpiScale);

    if (!m_swapChain)
    {
        return CreateSwapChain(widthPx, heightPx, dpiScale);
    }

    if (widthPx == m_widthPx && heightPx == m_heightPx && std::abs(dpiScale - m_dpiScale) < 0.001f)
    {
        return true;
    }

    m_d2dContext->SetTarget(nullptr);
    m_targetBitmap = nullptr;
    m_d3dContext->Flush();

    HRESULT hr = m_swapChain->ResizeBuffers(
        2,
        widthPx,
        heightPx,
        DXGI_FORMAT_B8G8R8A8_UNORM,
        DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);

    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
    {
        auto panel = m_panel;
        Shutdown();
        return Initialize(panel) && Resize(widthPx, heightPx, dpiScale);
    }

    if (FAILED(hr))
    {
        return false;
    }

    m_widthPx = widthPx;
    m_heightPx = heightPx;
    m_dpiScale = dpiScale;

    ApplySwapChainTransform(m_dpiScale);
    return BindBackBuffer();
}

void GraphicsDevice::ApplySwapChainTransform(float dpiScale)
{
    if (!m_swapChain)
    {
        return;
    }

    DXGI_MATRIX_3X2_F transform{};
    transform._11 = 1.0f / dpiScale;
    transform._22 = 1.0f / dpiScale;
    m_swapChain->SetMatrixTransform(&transform);
}

bool GraphicsDevice::BindBackBuffer()
{
    winrt::com_ptr<IDXGISurface> backBuffer;
    HRESULT hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.put()));
    if (FAILED(hr))
    {
        return false;
    }

    const float dpi = 96.0f * m_dpiScale;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi,
        dpi);

    hr = m_d2dContext->CreateBitmapFromDxgiSurface(backBuffer.get(), &props, m_targetBitmap.put());
    if (FAILED(hr))
    {
        return false;
    }

    m_d2dContext->SetDpi(dpi, dpi);
    m_d2dContext->SetTarget(m_targetBitmap.get());
    return true;
}

bool GraphicsDevice::BeginDraw()
{
    std::lock_guard lock(m_renderMutex);
    if (!IsReady())
    {
        return false;
    }

    if (m_frameLatencyWaitable)
    {
        // Wait briefly for the previous frame to finish presenting (keeps latency <= 1 frame).
        WaitForSingleObjectEx(m_frameLatencyWaitable, 16, TRUE);
    }

    m_d2dContext->BeginDraw();
    return true;
}

bool GraphicsDevice::EndDrawAndPresent()
{
    std::lock_guard lock(m_renderMutex);
    if (!IsReady())
    {
        return false;
    }

    HRESULT hr = m_d2dContext->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET)
    {
        auto panel = m_panel;
        uint32_t w = m_widthPx;
        uint32_t h = m_heightPx;
        float s = m_dpiScale;
        Shutdown();
        if (Initialize(panel))
        {
            Resize(w, h, s);
        }
        return false;
    }

    DXGI_PRESENT_PARAMETERS params{};
    hr = m_swapChain->Present1(1, 0, &params);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
    {
        auto panel = m_panel;
        uint32_t w = m_widthPx;
        uint32_t h = m_heightPx;
        float s = m_dpiScale;
        Shutdown();
        if (Initialize(panel))
        {
            Resize(w, h, s);
        }
        return false;
    }

    return SUCCEEDED(hr);
}

} // namespace brink
