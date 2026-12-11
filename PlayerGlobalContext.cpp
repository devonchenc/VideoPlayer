#include "PlayerGlobalContext.h"

#include <libavutil/hwcontext_d3d11va.h>

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3d12.lib")

/* static */ CPlayerGlobalContext& CPlayerGlobalContext::GetInstance()
{
    static CPlayerGlobalContext context;
    return context;
}

CPlayerGlobalContext::~CPlayerGlobalContext()
{
    if (m_initialized)
    {
        avformat_network_deinit();
        m_initialized = false;
    }
}

HRESULT CPlayerGlobalContext::Initialize()
{
    std::lock_guard lock(m_mutex);

    if (m_initialized)
        return S_OK;

    HRESULT hr = RegisterWindowClass();
    if (FAILED(hr))
        return hr;

    hr = InitializeFFmpeg();
    if (FAILED(hr))
        return hr;

    hr = InitializeDXGI();
    if (FAILED(hr))
        return hr;

    hr = InitializeD3D11();
    if (FAILED(hr))
    {
        m_d3d11Available = false;
    }
    else
    {
        InitializeD3D11VideoDevice();
    }

    hr = InitializeD3D12();
    if (FAILED(hr))
    {
        m_d3d12Available = false;
    }

    if (m_d3d11Available && m_d3d12Available)
    {
        hr = InitializeSharedFence();
        if (FAILED(hr))
            return hr;
    }

    m_initialized = true;

    return S_OK;
}

HRESULT CPlayerGlobalContext::RegisterWindowClass()
{
    WNDCLASSEXW wndclass{};
    wndclass.cbSize = sizeof(wndclass);
    wndclass.style = CS_HREDRAW | CS_VREDRAW;
    wndclass.lpfnWndProc = PlayerWindowProc;
    wndclass.cbClsExtra = 0;
    wndclass.cbWndExtra = 0;
    wndclass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wndclass.hInstance = GetModuleHandle(nullptr);
    wndclass.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wndclass.lpszMenuName = nullptr;
    wndclass.lpszClassName = L"VideoPlayerWindow";

    if (!RegisterClassEx(&wndclass))
    {
        const DWORD error = GetLastError();
        if (error != ERROR_CLASS_ALREADY_EXISTS)
            return HRESULT_FROM_WIN32(error);
    }

    return S_OK;
}

/* static */ LRESULT CALLBACK CPlayerGlobalContext::PlayerWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

HRESULT CPlayerGlobalContext::InitializeFFmpeg()
{
    const int result = avformat_network_init();

    if (result < 0)
        return E_FAIL;

    return S_OK;
}

HRESULT CPlayerGlobalContext::InitializeDXGI()
{
    UINT factoryFlags = 0;

#ifdef _DEBUG
    factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
#endif

    // Create DXGI Factory
    HRESULT hr = CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory));
    if (FAILED(hr))
        return hr;

    // Select GPU Adapter
    for (UINT index = 0; ; ++index)
    {
        ComPtr<IDXGIAdapter1> adapter;
        hr = m_factory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;

        if (FAILED(hr))
            return hr;

        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);

        // Skip software adapters
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            continue;

        // Skip Microsoft Basic Render Driver
        if (desc.VendorId == 0x1414 && desc.DeviceId == 0x008c)
            continue;

        m_adapter = adapter;
        break;
    }

    if (!m_adapter)
        return DXGI_ERROR_UNSUPPORTED;

    return hr;
}

HRESULT CPlayerGlobalContext::InitializeD3D11()
{
    UINT createDeviceFlags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
#ifdef _DEBUG
    createDeviceFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    ComPtr<ID3D11Device> d3d11Device;
    ComPtr<ID3D11DeviceContext> d3d11DeviceContext;

    HRESULT hr = D3D11CreateDevice(m_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, createDeviceFlags,
        nullptr, 0, D3D11_SDK_VERSION, &d3d11Device, nullptr, &d3d11DeviceContext);
    if (FAILED(hr))
        return hr;

    hr = d3d11Device.As(&m_d3d11Device);
    if (FAILED(hr))
        return hr;

    hr = d3d11DeviceContext.As(&m_d3d11DeviceContext);
    if (FAILED(hr))
        return hr;

    m_d3d11Available = true;

    return hr;
}

HRESULT CPlayerGlobalContext::InitializeD3D11VideoDevice()
{
    if (!m_d3d11Device || !m_d3d11DeviceContext)
        return E_UNEXPECTED;

    HRESULT hr = m_d3d11Device.As(&m_d3d11VideoDevice);
    if (FAILED(hr))
        return hr;

    hr = m_d3d11DeviceContext.As(&m_d3d11VideoDeviceContext);
    if (FAILED(hr))
        return hr;

    OutputDebugString(L"D3D11 video device is available on this system.\n");

    return S_OK;
}

HRESULT CPlayerGlobalContext::InitializeD3D12()
{
#ifdef _DEBUG
    // Enable D3D12 debug layer when available
    ComPtr<ID3D12Debug> debugController;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
    {
        debugController->EnableDebugLayer();
    }
#endif

    // Create shared D3D12 Device
    HRESULT hr = D3D12CreateDevice(m_adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_d3d12Device));
    if (FAILED(hr))
        return hr;

    // Create command queue
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.NodeMask = 0;

    hr = m_d3d12Device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_d3d12CommandQueue));
    if (FAILED(hr))
        return hr;

    m_d3d12Available = true;

    return hr;
}

HRESULT CPlayerGlobalContext::InitializeSharedFence()
{
    // Create a shared D3D12 fence
    HRESULT hr = m_d3d12Device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m_sharedFence12));
    if (FAILED(hr))
        return hr;

    // Create shared handle
    HANDLE sharedFenceHandle = nullptr;
    hr = m_d3d12Device->CreateSharedHandle(m_sharedFence12.Get(), nullptr, GENERIC_ALL, nullptr, &sharedFenceHandle);
    if (FAILED(hr))
        return hr;

    m_sharedFenceHandle.reset(sharedFenceHandle);

    // Open the shared fence in D3D11
    hr = m_d3d11Device->OpenSharedFence(m_sharedFenceHandle.get(), IID_PPV_ARGS(&m_sharedFence11));
    if (FAILED(hr))
    {
        m_sharedFenceHandle.reset();
        return hr;
    }

    return S_OK;
}

bool CPlayerGlobalContext::IsD3D11VideoDecodeSupported(AVCodecID codecId, int profile, int width, int height) const
{
    if (!m_d3d11VideoDevice || width <= 0 || height <= 0)
        return false;

    GUID decoderProfile{};
    DXGI_FORMAT outputFormat;

    switch (codecId)
    {
    case AV_CODEC_ID_H264:
    {
        switch (profile)
        {
        case AV_PROFILE_UNKNOWN:
        case AV_PROFILE_H264_BASELINE:
        case AV_PROFILE_H264_CONSTRAINED_BASELINE:
        case AV_PROFILE_H264_MAIN:
        case AV_PROFILE_H264_EXTENDED:
        case AV_PROFILE_H264_HIGH:
            decoderProfile = D3D11_DECODER_PROFILE_H264_VLD_NOFGT;
            outputFormat = DXGI_FORMAT_NV12;
            break;
        default:
            return false;
        }
        break;
    }
    case AV_CODEC_ID_HEVC:
    {
        switch (profile)
        {
        case AV_PROFILE_HEVC_MAIN:
        case AV_PROFILE_HEVC_MAIN_STILL_PICTURE:
            decoderProfile = D3D11_DECODER_PROFILE_HEVC_VLD_MAIN;
            outputFormat = DXGI_FORMAT_NV12;
            break;
        case AV_PROFILE_HEVC_MAIN_10:
            decoderProfile = D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10;
            outputFormat = DXGI_FORMAT_P010;
            break;
        default:
            return false;
        }
        break;
    }
    case AV_CODEC_ID_AV1:
    {
        switch (profile)
        {
        case AV_PROFILE_AV1_MAIN:
            decoderProfile = D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0;
            outputFormat = DXGI_FORMAT_NV12;
            break;
        default:
            return false;
        }
        break;
    }
    default:
        return false;
    }

    // Check whether the decoder profile is supported
    UINT profileCount = m_d3d11VideoDevice->GetVideoDecoderProfileCount();
    bool profileSupported = false;

    for (UINT i = 0; i < profileCount; ++i)
    {
        GUID supportedProfile{};
        HRESULT hr = m_d3d11VideoDevice->GetVideoDecoderProfile(i, &supportedProfile);
        if (SUCCEEDED(hr) && IsEqualGUID(decoderProfile, supportedProfile))
        {
            profileSupported = true;
            break;
        }
    }

    if (!profileSupported)
        return false;

    // Check whether output format is supported
    BOOL formatSupported = FALSE;
    HRESULT hr = m_d3d11VideoDevice->CheckVideoDecoderFormat(&decoderProfile, outputFormat, &formatSupported);
    if (FAILED(hr) || !formatSupported)
        return false;

    // Check whether the decoder supports the specified resolution
    D3D11_VIDEO_DECODER_DESC decoderDesc{};
    decoderDesc.Guid = decoderProfile;
    decoderDesc.SampleWidth = static_cast<UINT>(width);
    decoderDesc.SampleHeight = static_cast<UINT>(height);
    decoderDesc.OutputFormat = outputFormat;

    UINT configCount = 0;
    hr = m_d3d11VideoDevice->GetVideoDecoderConfigCount(&decoderDesc, &configCount);
    if (FAILED(hr) || configCount == 0)
        return false;

    return true;
}

HRESULT CPlayerGlobalContext::SignalDecodeComplete(AVBufferRef* hwDeviceContext, UINT64* fenceValue)
{
    AVHWDeviceContext* deviceContext = reinterpret_cast<AVHWDeviceContext*>(hwDeviceContext->data);
    AVD3D11VADeviceContext* d3d11vaContext = static_cast<AVD3D11VADeviceContext*>(deviceContext->hwctx);

    // Synchronize access to FFmpeg's immediate context
    d3d11vaContext->lock(d3d11vaContext->lock_ctx);

    *fenceValue = ++m_decodeFenceValue;

    HRESULT hr = m_d3d11DeviceContext->Signal(m_sharedFence11.Get(), *fenceValue);

    d3d11vaContext->unlock(d3d11vaContext->lock_ctx);

    return hr;
}

HRESULT CPlayerGlobalContext::WaitForDecodeComplete(UINT64 fenceValue) const
{
    if (!m_d3d12CommandQueue || !m_sharedFence12)
        return E_INVALIDARG;

    return m_d3d12CommandQueue->Wait(m_sharedFence12.Get(), fenceValue);
}
