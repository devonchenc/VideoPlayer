#include "PlayerGlobalContext.h"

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

    hr = InitializeD3D12();
    if (FAILED(hr))
    {
        m_d3d12Available = false;
    }
    else
    {
        InitializeVideoDevice();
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

HRESULT CPlayerGlobalContext::InitializeD3D12()
{
    UINT factoryFlags = 0;

#ifdef _DEBUG
    // Enable D3D12 debug layer when available
    ComPtr<ID3D12Debug> debugController;

    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
    {
        debugController->EnableDebugLayer();
        factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
    }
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

        hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr);
        if (FAILED(hr))
            continue;

        m_adapter = adapter;
        break;
    }

    if (!m_adapter)
        return DXGI_ERROR_UNSUPPORTED;

    // Create shared D3D12 Device
    hr = D3D12CreateDevice(m_adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device));
    if (FAILED(hr))
        return hr;

    // Create command queue
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.NodeMask = 0;

    hr = m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_commandQueue));
    if (FAILED(hr))
        return hr;

    m_d3d12Available = true;

    return hr;
}

HRESULT CPlayerGlobalContext::InitializeVideoDevice()
{
    HRESULT hr = m_device.As(&m_videoDevice);
    if (FAILED(hr))
        return hr;

    OutputDebugString(L"D3D12 video device is supported.\n");

    return hr;
}

bool CPlayerGlobalContext::IsVideoDecodeSupported(AVCodecID codecId, int profile, int width, int height) const
{
    if (!m_videoDevice || width <= 0 || height <= 0)
        return false;

    D3D12_VIDEO_DECODE_CONFIGURATION configuration{};
    configuration.BitstreamEncryption = D3D12_BITSTREAM_ENCRYPTION_TYPE_NONE;
    configuration.InterlaceType = D3D12_VIDEO_FRAME_CODED_INTERLACE_TYPE_NONE;

    DXGI_FORMAT decodeFormat = DXGI_FORMAT_UNKNOWN;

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
            configuration.DecodeProfile = D3D12_VIDEO_DECODE_PROFILE_H264;
            decodeFormat = DXGI_FORMAT_NV12;
            break;
        default:
            // Unsupported H.264 profile
            return false;
        }
        break;
    }
    case AV_CODEC_ID_HEVC:
    {
        switch (profile)
        {
        case AV_PROFILE_HEVC_MAIN:
            configuration.DecodeProfile = D3D12_VIDEO_DECODE_PROFILE_HEVC_MAIN;
            decodeFormat = DXGI_FORMAT_NV12;
            break;
            //case AV_PROFILE_HEVC_MAIN_10:
            //    configuration.DecodeProfile = D3D12_VIDEO_DECODE_PROFILE_HEVC_MAIN10;
            //    decodeFormat = DXGI_FORMAT_P010;
            //    break;
        default:
            // Unsupported or unknown HEVC profile
            return false;
        }
        break;
    }
    case AV_CODEC_ID_AV1:
    {
        switch (profile)
        {
        case AV_PROFILE_AV1_MAIN:
            configuration.DecodeProfile = D3D12_VIDEO_DECODE_PROFILE_AV1_PROFILE0;
            decodeFormat = DXGI_FORMAT_NV12;
            break;
        default:
            return false;
        }

        break;
    }
    default:
        return false;
    }

    D3D12_FEATURE_DATA_VIDEO_DECODE_SUPPORT support{};
    support.NodeIndex = 0;
    support.Configuration = configuration;
    support.Width = static_cast<UINT>(width);
    support.Height = static_cast<UINT>(height);
    support.DecodeFormat = decodeFormat;

    // Unknown frame rate and bitrate.
    support.FrameRate = { 0, 1 };
    support.BitRate = 0;

    HRESULT hr = m_videoDevice->CheckFeatureSupport(D3D12_FEATURE_VIDEO_DECODE_SUPPORT, &support, sizeof(support));
    if (FAILED(hr))
        return false;

    return (support.SupportFlags & D3D12_VIDEO_DECODE_SUPPORT_FLAG_SUPPORTED) != 0;
}
