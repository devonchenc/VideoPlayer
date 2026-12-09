#pragma once

#include <mutex>
#include <Windows.h>
#include <wrl/client.h>
#include <initguid.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3d12video.h>
#include "ResourceUtils.h"

using Microsoft::WRL::ComPtr;

class CPlayerGlobalContext
{
public:
    static CPlayerGlobalContext& GetInstance();

    CPlayerGlobalContext(const CPlayerGlobalContext&) = delete;
    CPlayerGlobalContext( CPlayerGlobalContext&&) = delete;
    CPlayerGlobalContext& operator=(const CPlayerGlobalContext&) = delete;
    CPlayerGlobalContext& operator=(CPlayerGlobalContext&&) = delete;

public:
    HRESULT Initialize();
    bool IsInitialized() const { return m_initialized; }
    bool IsD3D11Available() const { return m_d3d11Available; }
    bool IsD3D12Available() const { return m_d3d12Available; }
    bool IsD3D11VideoDeviceAvailable() const { return m_d3d11VideoDevice != nullptr && m_d3d11VideoDeviceContext != nullptr; }
    bool IsD3D11VideoDecodeSupported(AVCodecID codecId, int profile, int width, int height) const;
    HRESULT SignalDecodeComplete(AVBufferRef* hwDeviceContext, UINT64* fenceValue);
    HRESULT WaitForDecodeComplete(UINT64 fenceValue) const;

    ComPtr<IDXGIFactory6> GetFactory() const { return m_factory; }
    ComPtr<ID3D11Device> GetD3D11Device() const { return m_d3d11Device; }
    ComPtr<ID3D12Device> GetD3D12Device() const { return m_d3d12Device; }
    ComPtr<ID3D12CommandQueue> GetD3D12CommandQueue() const { return m_d3d12CommandQueue; }

private:
    CPlayerGlobalContext() = default;
    ~CPlayerGlobalContext();

private:
    HRESULT RegisterWindowClass();
    static LRESULT CALLBACK PlayerWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    HRESULT InitializeFFmpeg();
    HRESULT InitializeDXGI();
    HRESULT InitializeD3D11();
    HRESULT InitializeD3D11VideoDevice();
    HRESULT InitializeD3D12();
    HRESULT InitializeSharedFence();

private:
    std::mutex m_mutex;
    bool m_initialized{ false };
    bool m_d3d11Available{ false };
    bool m_d3d12Available{ false };

    ComPtr<IDXGIFactory6> m_factory;
    ComPtr<IDXGIAdapter1> m_adapter;

    ComPtr<ID3D11Device5> m_d3d11Device;
    ComPtr<ID3D11DeviceContext4> m_d3d11DeviceContext;
    ComPtr<ID3D11VideoDevice> m_d3d11VideoDevice;
    ComPtr<ID3D11VideoContext> m_d3d11VideoDeviceContext;

    ComPtr<ID3D12Device> m_d3d12Device;
    ComPtr<ID3D12CommandQueue> m_d3d12CommandQueue;

    ComPtr<ID3D11Fence> m_sharedFence11;
    ComPtr<ID3D12Fence> m_sharedFence12;
    UINT64 m_decodeFenceValue{ 0 };
    HandlePtr m_sharedFenceHandle{ nullptr };
};
