#include "D3D12Renderer.h"

#include <D3DCompiler.h>
#include <libavutil/hwcontext_d3d12va.h>
#include "PlayerGlobalContext.h"
#include "ResourceUtils.h"

#pragma comment(lib, "D3DCompiler.lib")

namespace
{
    constexpr DXGI_FORMAT VIDEO_TEXTURE_FORMAT = DXGI_FORMAT_NV12;
    constexpr DXGI_FORMAT VIDEO_Y_SRV_FORMAT_NV12 = DXGI_FORMAT_R8_UNORM;
    constexpr DXGI_FORMAT VIDEO_UV_SRV_FORMAT_NV12 = DXGI_FORMAT_R8G8_UNORM;
    constexpr DXGI_FORMAT VIDEO_Y_SRV_FORMAT_P010 = DXGI_FORMAT_R16_UNORM;
    constexpr DXGI_FORMAT VIDEO_UV_SRV_FORMAT_P010 = DXGI_FORMAT_R16G16_UNORM;
    constexpr DXGI_FORMAT RENDER_TARGET_FORMAT = DXGI_FORMAT_B8G8R8A8_UNORM;
    constexpr UINT CONSTANT_BUFFER_SIZE = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;

    struct ColorConversionConstants
    {
        std::array<float, 4> yuvScaleOffset;    // yOffset, yScale, uvOffset, uvScale
        std::array<float, 4> matrixRow0;
        std::array<float, 4> matrixRow1;
        std::array<float, 4> matrixRow2;
        UINT arraySlice;
        UINT transferType;
        UINT padding[2]{};
    };

    bool GetYuvMatrixCoefficients(AVColorSpace colorSpace, float& kr, float& kb)
    {
        switch (colorSpace)
        {
        case AVCOL_SPC_BT709:
            kr = 0.2126f;
            kb = 0.0722f;
            return true;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
            kr = 0.2990f;
            kb = 0.1140f;
            return true;
        case AVCOL_SPC_BT2020_NCL:
            kr = 0.2627f;
            kb = 0.0593f;
            return true;
        case AVCOL_SPC_FCC:
            kr = 0.30f;
            kb = 0.11f;
            return true;
        case AVCOL_SPC_SMPTE240M:
            kr = 0.2122f;
            kb = 0.0865f;
            return true;
        default:
            return false;
        }
    }
}

HRESULT CD3D12Renderer::Initialize(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return E_INVALIDARG;

    CPlayerGlobalContext& context = CPlayerGlobalContext::GetInstance();

    m_hwnd = hwnd;
    m_factory = context.GetFactory();
    m_device = context.GetD3D12Device();
    m_commandQueue = context.GetD3D12CommandQueue();

    HRESULT hr = CreateCommandObjects();
    if (FAILED(hr))
        return hr;

    hr = CreateFence();
    if (FAILED(hr))
        return hr;

    hr = CreateRootSignature();
    if (FAILED(hr))
        return hr;

    hr = CreatePipelineState();
    if (FAILED(hr))
        return hr;

    hr = CreateColorConversionBuffer();
    if (FAILED(hr))
        return hr;

    return S_OK;
}

HRESULT CD3D12Renderer::Resize(UINT width, UINT height)
{
    if (width == 0 || height == 0)
    {
        m_isMinimized = true;
        return S_OK;
    }

    m_isMinimized = false;

    if (!m_swapChain)
    {
        HRESULT hr = CreateSwapChain(m_hwnd, width, height);
        if (FAILED(hr))
            return hr;

        hr = CreateRenderTargetViews();
        if (FAILED(hr))
            return hr;

        hr = CreateVideoSrvHeap();
        if (FAILED(hr))
            return hr;

        m_windowWidth = width;
        m_windowHeight = height;

        return S_OK;
    }

    if (width == m_windowWidth && height == m_windowHeight)
        return S_OK;

    // Wait until the GPU finishes using the old buffers
    HRESULT hr = WaitForGpu();
    if (FAILED(hr))
        return hr;

    // Release old back buffers
    for (ComPtr<ID3D12Resource>& renderTarget : m_renderTargets)
        renderTarget.Reset();

    // Resize swap chain buffers
    hr = m_swapChain->ResizeBuffers(FRAME_COUNT, width, height, RENDER_TARGET_FORMAT, 0);
    if (FAILED(hr))
        return hr;

    // Recreate render target views
    hr = CreateRenderTargetViews();
    if (FAILED(hr))
        return hr;

    m_windowWidth = width;
    m_windowHeight = height;

    return S_OK;
}

HRESULT CD3D12Renderer::UploadVideoFrame(const AVFrame* frame)
{
    if (m_isMinimized)
        return S_OK;

    if (!frame || !frame->data[0])
        return E_INVALIDARG;

    if (!m_swapChain)
        return E_POINTER;

    if (frame->format == AV_PIX_FMT_NV12)
        return UploadSoftwareFrame(frame);
    else if (frame->format == AV_PIX_FMT_D3D11)
        return PrepareD3D11Frame(frame);
    else if (frame->format == AV_PIX_FMT_D3D12)
        return PrepareD3D12Frame(frame);
    else
    {
        OutputDebugString(L"Unsupported pixel format.\n");
        return E_FAIL;
    }
}

HRESULT CD3D12Renderer::UploadSoftwareFrame(const AVFrame* frame)
{
    if (!frame || frame->format != AV_PIX_FMT_NV12)
        return E_INVALIDARG;

    const UINT videoWidth = frame->width;
    const UINT videoHeight = frame->height;

    const UINT backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    FrameContext& frameContext = m_frames[backBufferIndex];

    // Recreate resources if video size changes
    if (!m_videoTexture || m_videoWidth != videoWidth || m_videoHeight != videoHeight)
    {
        // Wait for previous GPU usage before releasing old textures
        HRESULT hr;
        if (frameContext.fenceValue != 0)
        {
            hr = WaitForFence(frameContext.fenceValue);
            if (FAILED(hr))
                return hr;
        }

        hr = CreateVideoTexture(videoWidth, videoHeight);
        if (FAILED(hr))
            return hr;

        // Y Plane SRV
        D3D12_SHADER_RESOURCE_VIEW_DESC ySrvDesc{};
        ySrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        ySrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        ySrvDesc.Texture2D.MostDetailedMip = 0;
        ySrvDesc.Texture2D.MipLevels = 1;
        ySrvDesc.Texture2D.PlaneSlice = 0;
        ySrvDesc.Format = VIDEO_Y_SRV_FORMAT_NV12;

        m_device->CreateShaderResourceView(m_videoTexture.Get(), &ySrvDesc, m_videoYSrvHandle);

        // UV Plane SRV
        D3D12_SHADER_RESOURCE_VIEW_DESC uvSrvDesc{};
        uvSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        uvSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        uvSrvDesc.Texture2D.MostDetailedMip = 0;
        uvSrvDesc.Texture2D.MipLevels = 1;
        uvSrvDesc.Texture2D.PlaneSlice = 1;
        uvSrvDesc.Format = VIDEO_UV_SRV_FORMAT_NV12;

        m_device->CreateShaderResourceView(m_videoTexture.Get(), &uvSrvDesc, m_videoUVSrvHandle);

        m_videoWidth = videoWidth;
        m_videoHeight = videoHeight;
    }

    HRESULT hr;
    // Wait until previous GPU usage has completed
    if (m_uploadFenceValue != 0)
    {
        hr = WaitForFence(m_uploadFenceValue);
        if (FAILED(hr))
            return hr;
    }

    for (UINT plane = 0; plane < 2; ++plane)
    {
        uint8_t* dst = m_mappedVideoData + m_videoFootprints[plane].Offset;
        const UINT dstStride = m_videoFootprints[plane].Footprint.RowPitch;
        const uint8_t* src = frame->data[plane];
        const int srcStride = frame->linesize[plane];
        const UINT numRows = m_videoNumRows[plane];
        const UINT64 rowSize = m_videoRowSizes[plane];

        if (std::abs(srcStride) < static_cast<int>(rowSize))
        {
            OutputDebugString(L"Source stride is less than required row size.\n");
            return E_FAIL;
        }

        for (UINT row = 0; row < numRows; ++row)
        {
            memcpy_s(dst + row * dstStride, dstStride, src + row * srcStride, static_cast<size_t>(rowSize));
        }
    }

    AVHWFramesContext* framesContext = reinterpret_cast<AVHWFramesContext*>(frame->hw_frames_ctx->data);
    AVPixelFormat pixelFormat = framesContext->sw_format;
    hr = UpdateColorConversionConstants(backBufferIndex, frame->colorspace, frame->color_range, frame->color_trc, pixelFormat, 0);
    if (FAILED(hr))
        return hr;

    // Copy upload buffer to GPU texture
    return CopyVideoPlanesToGpu();
}

HRESULT CD3D12Renderer::PrepareD3D11Frame(const AVFrame* frame)
{
    if (!frame || frame->format != AV_PIX_FMT_D3D11)
        return E_INVALIDARG;

    ID3D11Texture2D* texture = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
    if (!texture)
        return E_POINTER;

    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);

    if (desc.Format != DXGI_FORMAT_NV12 && desc.Format != DXGI_FORMAT_P010)
        return E_FAIL;

    if (!(desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED) || !(desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE))
    {
        // This texture cannot be opened using an NT shared handle
        return E_FAIL;
    }

    UINT arraySlice = static_cast<UINT>(reinterpret_cast<intptr_t>(frame->data[1]));
    if (arraySlice < 0 || arraySlice >= desc.ArraySize)
        return E_FAIL;

    AVHWFramesContext* framesContext = reinterpret_cast<AVHWFramesContext*>(frame->hw_frames_ctx->data);
    AVPixelFormat pixelFormat = framesContext->sw_format;
    const UINT backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    HRESULT hr = UpdateColorConversionConstants(backBufferIndex, frame->colorspace, frame->color_range, frame->color_trc, pixelFormat, arraySlice);
    if (FAILED(hr))
        return hr;

    FramePtr frameRef(av_frame_clone(frame));
    if (!frameRef)
        return E_OUTOFMEMORY;

    m_videoWidth = frame->width;;
    m_videoHeight = frame->height;

    // Retain the hardware frame until GPU has finished using its resources
    m_pendingHardwareFrame = std::move(frameRef);

    return S_OK;
}

HRESULT CD3D12Renderer::OpenSharedTexture(ID3D11Texture2D* texture, FrameContext& frameContext)
{
    if (!texture)
        return E_INVALIDARG;

    ComPtr<IDXGIResource1> dxgiResource;
    HRESULT hr = texture->QueryInterface(IID_PPV_ARGS(&dxgiResource));
    if (FAILED(hr))
        return hr;

    HANDLE sharedHandle = nullptr;
    hr = dxgiResource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &sharedHandle);
    if (FAILED(hr))
        return hr;

    hr = m_device->OpenSharedHandle(sharedHandle, IID_PPV_ARGS(&frameContext.sharedTexture));

    CloseHandle(sharedHandle);

    return hr;
}

HRESULT CD3D12Renderer::PrepareD3D12Frame(const AVFrame* frame)
{
    if (!frame || frame->format != AV_PIX_FMT_D3D12)
        return E_INVALIDARG;

    AVD3D12VAFrame* hwFrame = reinterpret_cast<AVD3D12VAFrame*>(frame->data[0]);
    if (!hwFrame || !hwFrame->texture)
        return E_POINTER;

    const D3D12_RESOURCE_DESC textureDesc = hwFrame->texture->GetDesc();
    if (textureDesc.Format != DXGI_FORMAT_NV12)
        return E_FAIL;

    if (textureDesc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
        return E_FAIL;

    if (hwFrame->subresource_index < 0 || hwFrame->subresource_index >= textureDesc.DepthOrArraySize)
        return E_FAIL;

    // Wait for hardware decoding to complete
    HRESULT hr;
    if (hwFrame->sync_ctx.fence && hwFrame->sync_ctx.fence_value > 0)
    {
        hr = m_commandQueue->Wait(hwFrame->sync_ctx.fence, hwFrame->sync_ctx.fence_value);
        if (FAILED(hr))
            return hr;
    }

    AVHWFramesContext* framesContext = reinterpret_cast<AVHWFramesContext*>(frame->hw_frames_ctx->data);
    AVPixelFormat pixelFormat = framesContext->sw_format;
    const UINT backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    FrameContext& frameContext = m_frames[backBufferIndex];

    hr = UpdateColorConversionConstants(backBufferIndex, frame->colorspace, frame->color_range, frame->color_trc, pixelFormat, hwFrame->subresource_index);
    if (FAILED(hr))
        return hr;

    FramePtr frameRef(av_frame_clone(frame));
    if (!frameRef)
        return E_OUTOFMEMORY;

    m_videoWidth = frame->width;;
    m_videoHeight = frame->height;

    // Retain the hardware frame until GPU has finished using its resources
    m_pendingHardwareFrame = std::move(frameRef);

    return S_OK;
}

HRESULT CD3D12Renderer::Render()
{
    if (m_isMinimized)
        return S_OK;

    if (!m_swapChain || !m_pipelineState)
        return E_UNEXPECTED;

    const UINT backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    FrameContext& frameContext = m_frames[backBufferIndex];

    HRESULT hr;
    // Wait for previous rendering to complete
    if (frameContext.fenceValue != 0)
    {
        hr = WaitForFence(frameContext.fenceValue);
        if (FAILED(hr))
            return hr;
    }

    // Reset command allocator and command list
    hr = frameContext.commandAllocator->Reset();
    if (FAILED(hr))
        return hr;

    hr = m_renderCommandList->Reset(frameContext.commandAllocator.Get(), m_pipelineState.Get());
    if (FAILED(hr))
        return hr;

    if (m_pendingHardwareFrame)
    {
        if (m_pendingHardwareFrame->format == AV_PIX_FMT_D3D11)
            RenderD3D11Frame();
        else if (m_pendingHardwareFrame->format == AV_PIX_FMT_D3D12)
            RenderD3D12Frame();
    }
    else
        RenderVideoFrame();

    if (FAILED(hr))
        return hr;

    // Close command list
    hr = m_renderCommandList->Close();
    if (FAILED(hr))
        return hr;

    // Execute command list
    ID3D12CommandList* commandLists[] = { m_renderCommandList.Get() };
    m_commandQueue->ExecuteCommandLists(1, commandLists);

    // Present
    hr = m_swapChain->Present(1, 0);

    // Signal GPU fence
    frameContext.fenceValue = SignalGpu();

    return hr;
}

void CD3D12Renderer::RenderD3D11Frame()
{
    ID3D11Texture2D* texture = reinterpret_cast<ID3D11Texture2D*>(m_pendingHardwareFrame->data[0]);
    if (!texture)
        return;

    // Safe to release previous hardware AVFrame
    const UINT backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    FrameContext& frameContext = m_frames[backBufferIndex];
    frameContext.hardwareFrame.reset();

    // Wait for D3D11VA decoding to complete
    const UINT64* decodeFenceValue = reinterpret_cast<const UINT64*>(m_pendingHardwareFrame->opaque_ref->data);
    HRESULT hr = CPlayerGlobalContext::GetInstance().WaitForDecodeComplete(*decodeFenceValue);
    if (FAILED(hr))
        return;

    hr = OpenSharedTexture(texture, frameContext);
    if (FAILED(hr))
        return;

    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);

    bool isP010Format = (desc.Format == DXGI_FORMAT_P010);
    UINT arraySlice = static_cast<UINT>(reinterpret_cast<intptr_t>(m_pendingHardwareFrame->data[1]));

    // Create shader resource view
    // Y Plane SRV
    D3D12_SHADER_RESOURCE_VIEW_DESC ySrvDesc{};
    ySrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    ySrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ySrvDesc.Texture2DArray.MostDetailedMip = 0;
    ySrvDesc.Texture2DArray.MipLevels = 1;
    ySrvDesc.Texture2DArray.FirstArraySlice = arraySlice;
    ySrvDesc.Texture2DArray.ArraySize = 1;
    ySrvDesc.Texture2DArray.PlaneSlice = 0;
    ySrvDesc.Format = isP010Format ? VIDEO_Y_SRV_FORMAT_P010 : VIDEO_Y_SRV_FORMAT_NV12;
    m_device->CreateShaderResourceView(frameContext.sharedTexture.Get(), &ySrvDesc, m_videoYSrvHandle);

    // UV Plane SRV
    D3D12_SHADER_RESOURCE_VIEW_DESC uvSrvDesc{};
    uvSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    uvSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    uvSrvDesc.Texture2DArray.MostDetailedMip = 0;
    uvSrvDesc.Texture2DArray.MipLevels = 1;
    uvSrvDesc.Texture2DArray.FirstArraySlice = arraySlice;
    uvSrvDesc.Texture2DArray.ArraySize = 1;
    uvSrvDesc.Texture2DArray.PlaneSlice = 1;
    uvSrvDesc.Format = isP010Format ? VIDEO_UV_SRV_FORMAT_P010 : VIDEO_UV_SRV_FORMAT_NV12;
    m_device->CreateShaderResourceView(frameContext.sharedTexture.Get(), &uvSrvDesc, m_videoUVSrvHandle);

    // Transition COMMON -> PIXEL_SHADER_RESOURCE
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = frameContext.sharedTexture.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    m_renderCommandList->ResourceBarrier(1, &barrier);

    RenderVideoFrame();

    // Transition PIXEL_SHADER_RESOURCE -> COMMON
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;

    m_renderCommandList->ResourceBarrier(1, &barrier);

    // Keep AVFrame alive
    frameContext.hardwareFrame = std::move(m_pendingHardwareFrame);
}

void CD3D12Renderer::RenderD3D12Frame()
{
    AVD3D12VAFrame* hwFrame = reinterpret_cast<AVD3D12VAFrame*>(m_pendingHardwareFrame->data[0]);
    if (!hwFrame || !hwFrame->texture)
        return;

    // Safe to release previous hardware AVFrame
    const UINT backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    FrameContext& frameContext = m_frames[backBufferIndex];
    frameContext.hardwareFrame.reset();

    const D3D12_RESOURCE_DESC textureDesc = hwFrame->texture->GetDesc();
    bool isP010Format = (textureDesc.Format == DXGI_FORMAT_P010);

    // Create shader resource view
    // Y Plane SRV
    D3D12_SHADER_RESOURCE_VIEW_DESC ySrvDesc{};
    ySrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    ySrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ySrvDesc.Texture2D.MostDetailedMip = 0;
    ySrvDesc.Texture2D.MipLevels = 1;
    ySrvDesc.Texture2D.PlaneSlice = 0;
    ySrvDesc.Format = isP010Format ? VIDEO_Y_SRV_FORMAT_P010 : VIDEO_Y_SRV_FORMAT_NV12;
    m_device->CreateShaderResourceView(hwFrame->texture, &ySrvDesc, m_videoYSrvHandle);

    // UV Plane SRV
    D3D12_SHADER_RESOURCE_VIEW_DESC uvSrvDesc{};
    uvSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    uvSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    uvSrvDesc.Texture2D.MostDetailedMip = 0;
    uvSrvDesc.Texture2D.MipLevels = 1;
    uvSrvDesc.Texture2D.PlaneSlice = 1;
    uvSrvDesc.Format = isP010Format ? VIDEO_UV_SRV_FORMAT_P010 : VIDEO_UV_SRV_FORMAT_NV12;
    m_device->CreateShaderResourceView(hwFrame->texture, &uvSrvDesc, m_videoUVSrvHandle);

    // Transition COMMON -> PIXEL_SHADER_RESOURCE
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = hwFrame->texture;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    m_renderCommandList->ResourceBarrier(1, &barrier);

    RenderVideoFrame();

    // Transition PIXEL_SHADER_RESOURCE -> COMMON
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;

    m_renderCommandList->ResourceBarrier(1, &barrier);

    // Keep AVFrame alive
    frameContext.hardwareFrame = std::move(m_pendingHardwareFrame);
}

void CD3D12Renderer::Shutdown()
{
    if (m_commandQueue && m_fence && m_fenceEvent)
        WaitForGpu();

    m_renderCommandList.Reset();
    m_uploadCommandList.Reset();
    m_rtvHeap.Reset();
    m_swapChain.Reset();
    m_rootSignature.Reset();
    m_pipelineState.Reset();
    m_videoSrvHeap.Reset();
    m_uploadCommandAllocator.Reset();
    m_videoTexture.Reset();
    m_fence.Reset();
    m_vertexShader.Reset();
    m_pixelShader.Reset();
    m_pendingHardwareFrame.reset();

    for (FrameContext& frame : m_frames)
    {
        frame.commandAllocator.Reset();

        if (frame.colorConversionBuffer)
        {
            if (frame.mappedColorConversionData)
            {
                frame.colorConversionBuffer->Unmap(0, nullptr);
                frame.mappedColorConversionData = nullptr;
            }
            frame.colorConversionBuffer.Reset();
        }

        frame.hardwareFrame.reset();
    }

    for (ComPtr<ID3D12Resource>& target : m_renderTargets)
        target.Reset();

    if (m_videoUploadBuffer)
    {
        if (m_mappedVideoData)
        {
            m_videoUploadBuffer->Unmap(0, nullptr);
            m_mappedVideoData = nullptr;
        }
        m_videoUploadBuffer.Reset();
    }
}

void CD3D12Renderer::RenderVideoFrame()
{
    const UINT backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    FrameContext& frameContext = m_frames[backBufferIndex];
    ComPtr<ID3D12Resource>& backBuffer = m_renderTargets[backBufferIndex];

    // 1. Transition PRESENT -> RENDER_TARGET
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = backBuffer.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;

    m_renderCommandList->ResourceBarrier(1, &barrier);

    // 2. Set render target
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtvHandle.ptr += static_cast<SIZE_T>(backBufferIndex) * m_rtvDescriptorSize;
    m_renderCommandList->OMSetRenderTargets(1, &rtvHandle, FALSE, nullptr);

    // 3. Set viewport and scissor rect
    D3D12_VIEWPORT viewport = CalculateViewport();
    m_renderCommandList->RSSetViewports(1, &viewport);

    D3D12_RECT scissorRect{};
    scissorRect.left = 0;
    scissorRect.top = 0;
    scissorRect.right = static_cast<LONG>(m_windowWidth);
    scissorRect.bottom = static_cast<LONG>(m_windowHeight);

    m_renderCommandList->RSSetScissorRects(1, &scissorRect);

    // 4. Clear render target
    const float clearColor[] = { 0.0f, 0.0f, 0.0f, 1.0f };
    m_renderCommandList->ClearRenderTargetView(rtvHandle, clearColor, 0, nullptr);

    // 5. Bind pipeline and root signature
    m_renderCommandList->SetGraphicsRootSignature(m_rootSignature.Get());
    m_renderCommandList->SetPipelineState(m_pipelineState.Get());

    // 6. Bind video SRV descriptor heap
    ID3D12DescriptorHeap* descriptorHeaps[] = { m_videoSrvHeap.Get() };
    m_renderCommandList->SetDescriptorHeaps(1, descriptorHeaps);

    // 7. Bind SRV descriptor table
    m_renderCommandList->SetGraphicsRootDescriptorTable(0, m_videoSrvHeap->GetGPUDescriptorHandleForHeapStart());
    // Bind color conversion constant
    m_renderCommandList->SetGraphicsRootConstantBufferView(1, frameContext.colorConversionBuffer->GetGPUVirtualAddress());

    // 8. Draw fullscreen triangle
    m_renderCommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    m_renderCommandList->DrawInstanced(3, 1, 0, 0);

    // 9. Transition RENDER_TARGET -> PRESENT
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;

    m_renderCommandList->ResourceBarrier(1, &barrier);
}

HRESULT CD3D12Renderer::CreateCommandObjects()
{
    HRESULT hr;

    for (UINT i = 0; i < FRAME_COUNT; ++i)
    {
        hr = m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_frames[i].commandAllocator));
        if (FAILED(hr))
            return hr;
    }

    hr = m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_frames[0].commandAllocator.Get(), nullptr, IID_PPV_ARGS(&m_renderCommandList));
    if (FAILED(hr))
        return hr;

    // Command lists are initially open
    hr = m_renderCommandList->Close();
    if (FAILED(hr))
        return hr;

    hr = m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_uploadCommandAllocator));
    if (FAILED(hr))
        return hr;

    hr = m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_uploadCommandAllocator.Get(), nullptr, IID_PPV_ARGS(&m_uploadCommandList));
    if (FAILED(hr))
        return hr;

    hr = m_uploadCommandList->Close();
    if (FAILED(hr))
        return hr;

    return S_OK;
}

HRESULT CD3D12Renderer::CreateFence()
{
    HRESULT hr = m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence));
    if (FAILED(hr))
        return hr;

    m_fenceEvent.reset(CreateEvent(nullptr, FALSE, FALSE, nullptr));
    if (!m_fenceEvent)
        return HRESULT_FROM_WIN32(GetLastError());

    return S_OK;
}

HRESULT CD3D12Renderer::CreateSwapChain(HWND hwnd, UINT width, UINT height)
{
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = RENDER_TARGET_FORMAT;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = FRAME_COUNT;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = 0;

    ComPtr<IDXGISwapChain1> swapChain;
    HRESULT hr = m_factory->CreateSwapChainForHwnd(m_commandQueue.Get(), hwnd, &desc, nullptr, nullptr, &swapChain);
    if (FAILED(hr))
        return hr;

    hr = swapChain.As(&m_swapChain);
    if (FAILED(hr))
        return hr;

    // Disable Alt+Enter fullscreen switching
    return m_factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
}

HRESULT CD3D12Renderer::CreateRenderTargetViews()
{
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.NumDescriptors = FRAME_COUNT;
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    heapDesc.NodeMask = 0;

    m_rtvHeap.Reset();
    HRESULT hr = m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_rtvHeap));
    if (FAILED(hr))
        return hr;

    m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();

    for (UINT i = 0; i < FRAME_COUNT; ++i)
    {
        hr = m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_renderTargets[i]));
        if (FAILED(hr))
            return hr;

        m_device->CreateRenderTargetView(m_renderTargets[i].Get(), nullptr, handle);

        handle.ptr += m_rtvDescriptorSize;
    }

    return S_OK;
}

HRESULT CD3D12Renderer::CreateRootSignature()
{
    // 1. Define SRV Descriptor Range
    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 2;
    srvRange.BaseShaderRegister = 0;
    srvRange.RegisterSpace = 0;
    srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    // 2. Define Root Parameter
    D3D12_ROOT_PARAMETER rootParameter[2]{};
    // Parameter 0: SRV Descriptor Table (t0, t1)
    rootParameter[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rootParameter[0].DescriptorTable.NumDescriptorRanges = 1;
    rootParameter[0].DescriptorTable.pDescriptorRanges = &srvRange;
    rootParameter[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    // Parameter 1: Constant Buffer View (b0)
    rootParameter[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    rootParameter[1].Descriptor.ShaderRegister = 0;
    rootParameter[1].Descriptor.RegisterSpace = 0;
    rootParameter[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    // 3. Define Static Sampler
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MipLODBias = 0.0f;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
    sampler.MinLOD = 0.0f;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 0;
    sampler.RegisterSpace = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    // 4. Define Root Signature
    D3D12_ROOT_SIGNATURE_DESC rootSignatureDesc{};
    rootSignatureDesc.NumParameters = 2;
    rootSignatureDesc.pParameters = rootParameter;
    rootSignatureDesc.NumStaticSamplers = 1;
    rootSignatureDesc.pStaticSamplers = &sampler;
    rootSignatureDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    // 5. Serialize Root Signature
    ComPtr<ID3DBlob> signatureBlob;
    ComPtr<ID3DBlob> errorBlob;

    HRESULT hr = D3D12SerializeRootSignature(&rootSignatureDesc, D3D_ROOT_SIGNATURE_VERSION_1, &signatureBlob, &errorBlob);
    if (FAILED(hr))
    {
        if (errorBlob)
        {
            OutputDebugStringA(static_cast<const char*>(errorBlob->GetBufferPointer()));
        }

        return hr;
    }

    // 6. Create Root Signature
    return m_device->CreateRootSignature(0, signatureBlob->GetBufferPointer(), signatureBlob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
}

HRESULT CD3D12Renderer::CreatePipelineState()
{
    // 1. Compile shaders
    HRESULT hr = CompileShader(L"Shaders\\VideoVS.hlsl", "VSMain","vs_5_1", m_vertexShader);
    if (FAILED(hr))
        return hr;

    hr = CompileShader(L"Shaders\\VideoPS.hlsl", "PSMain", "ps_5_1", m_pixelShader);
    if (FAILED(hr))
        return hr;

    // 2. Initialize PSO description
    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature = m_rootSignature.Get();
    psoDesc.VS.pShaderBytecode = m_vertexShader->GetBufferPointer();
    psoDesc.VS.BytecodeLength = m_vertexShader->GetBufferSize();
    psoDesc.PS.pShaderBytecode = m_pixelShader->GetBufferPointer();
    psoDesc.PS.BytecodeLength = m_pixelShader->GetBufferSize();

    // 3. Blend State
    D3D12_BLEND_DESC& blendDesc = psoDesc.BlendState;
    blendDesc.AlphaToCoverageEnable = FALSE;
    blendDesc.IndependentBlendEnable = FALSE;

    D3D12_RENDER_TARGET_BLEND_DESC& rtBlend = blendDesc.RenderTarget[0];
    rtBlend.BlendEnable = FALSE;
    rtBlend.LogicOpEnable = FALSE;
    rtBlend.SrcBlend = D3D12_BLEND_ONE;
    rtBlend.DestBlend = D3D12_BLEND_ZERO;
    rtBlend.BlendOp = D3D12_BLEND_OP_ADD;
    rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
    rtBlend.DestBlendAlpha = D3D12_BLEND_ZERO;
    rtBlend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    rtBlend.LogicOp = D3D12_LOGIC_OP_NOOP;
    rtBlend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

    // 4. Rasterizer State
    D3D12_RASTERIZER_DESC& rasterizerDesc = psoDesc.RasterizerState;
    rasterizerDesc.FillMode = D3D12_FILL_MODE_SOLID;
    rasterizerDesc.CullMode = D3D12_CULL_MODE_NONE;
    rasterizerDesc.FrontCounterClockwise = FALSE;
    rasterizerDesc.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
    rasterizerDesc.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
    rasterizerDesc.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
    rasterizerDesc.DepthClipEnable = TRUE;
    rasterizerDesc.MultisampleEnable = FALSE;
    rasterizerDesc.AntialiasedLineEnable = FALSE;
    rasterizerDesc.ForcedSampleCount = 0;
    rasterizerDesc.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;

    // 5. Depth / Stencil State
    D3D12_DEPTH_STENCIL_DESC& depthStencilDesc = psoDesc.DepthStencilState;
    depthStencilDesc.DepthEnable = FALSE;
    depthStencilDesc.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    depthStencilDesc.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    depthStencilDesc.StencilEnable = FALSE;
    depthStencilDesc.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    depthStencilDesc.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;

    // 6. Input Layout
    psoDesc.InputLayout.pInputElementDescs = nullptr;
    psoDesc.InputLayout.NumElements = 0;

    // 7. Primitive Topology
    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;

    // 8. Render Target
    psoDesc.NumRenderTargets = 1;
    psoDesc.RTVFormats[0] = RENDER_TARGET_FORMAT;
    psoDesc.DSVFormat = DXGI_FORMAT_UNKNOWN;

    // 9. Multisampling
    psoDesc.SampleDesc.Count = 1;
    psoDesc.SampleDesc.Quality = 0;

    // 10. Other settings
    psoDesc.SampleMask = UINT_MAX;
    psoDesc.NodeMask = 0;
    psoDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

    // 11. Create PSO
    return m_device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&m_pipelineState));
}

HRESULT CD3D12Renderer::CreateColorConversionBuffer()
{
    for (UINT i = 0; i < FRAME_COUNT; i++)
    {
        D3D12_HEAP_PROPERTIES heapProps{};
        heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

        D3D12_RESOURCE_DESC bufferDesc{};
        bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufferDesc.Width = CONSTANT_BUFFER_SIZE;
        bufferDesc.Height = 1;
        bufferDesc.DepthOrArraySize = 1;
        bufferDesc.MipLevels = 1;
        bufferDesc.SampleDesc.Count = 1;
        bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        HRESULT hr = m_device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &bufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&m_frames[i].colorConversionBuffer));
        if (FAILED(hr))
            return hr;

        D3D12_RANGE readRange{ 0, 0 };
        hr = m_frames[i].colorConversionBuffer->Map(0, &readRange, reinterpret_cast<void**>(&m_frames[i].mappedColorConversionData));
        if (FAILED(hr))
            return hr;
    }

    return S_OK;
}

HRESULT CD3D12Renderer::UpdateColorConversionConstants(UINT frameIndex, AVColorSpace colorSpace, AVColorRange colorRange,
    AVColorTransferCharacteristic colorTrc, AVPixelFormat pixelFormat, UINT arraySlice)
{
    if (colorSpace == AVCOL_SPC_UNSPECIFIED)
        colorSpace = AVCOL_SPC_BT709;

    if (colorRange == AVCOL_RANGE_UNSPECIFIED)
        colorRange = AVCOL_RANGE_MPEG;

    if (colorSpace == m_frames[frameIndex].colorSpace && colorRange == m_frames[frameIndex].colorRange
        && colorTrc == m_frames[frameIndex].colorTrc && pixelFormat == m_frames[frameIndex].pixelFormat)
        return S_OK;

    float kr;
    float kb;
    if (!GetYuvMatrixCoefficients(colorSpace, kr, kb))
    {
        OutputDebugString(L"Unsupported color space.\n");
        return E_FAIL;
    }

    const bool is10Bit = (pixelFormat == AV_PIX_FMT_P010LE || pixelFormat == AV_PIX_FMT_P010BE);

    ColorConversionConstants constants{};

    switch (colorRange)
    {
    case AVCOL_RANGE_MPEG:
        if (is10Bit)
            constants.yuvScaleOffset = { 4096.0f / 65535.0f, 65535.0f / 56064.0f, 32768.0f / 65535.0f, 65535.0f / 57344.0f };
        else
            constants.yuvScaleOffset = { 16.0f / 255.0f, 255.0f / 219.0f, 128.0f / 255.0f, 255.0f / 224.0f };
        break;
    case AVCOL_RANGE_JPEG:
        if (is10Bit)
            constants.yuvScaleOffset = { 0.0f, 1.0f, 32768.0f / 65535.0f, 1.0f };
        else
            constants.yuvScaleOffset = { 0.0f, 1.0f, 128.0f / 255.0f, 1.0f };
        break;
    default:
        OutputDebugString(L"Unsupported color range.\n");
        return E_FAIL;
    }

    // Calculate YUV -> RGB matrix
    const float kg = 1.0f - kr - kb;
    const float rCr = 2.0f * (1.0f - kr);
    const float gCb = -2.0f * kb * (1.0f - kb) / kg;
    const float gCr = -2.0f * kr * (1.0f - kr) / kg;
    const float bCb = 2.0f * (1.0f - kb);

    // Store the transfer function identifier in matrixRow0[3]
    UINT transferType = 0;      // SDR
    if (colorTrc == AVCOL_TRC_SMPTE2084)
        transferType = 1;       // PQ
    else if (colorTrc == AVCOL_TRC_ARIB_STD_B67)
        transferType = 2;       // HLG

    constants.matrixRow0 = { 1.0f, 0.0f, rCr, 0.0f };
    constants.matrixRow1 = { 1.0f, gCb, gCr, 0.0f };
    constants.matrixRow2 = { 1.0f, bCb, 0.0f, 0.0f };

    constants.arraySlice = arraySlice;
    constants.transferType = transferType;

    memcpy_s(m_frames[frameIndex].mappedColorConversionData, CONSTANT_BUFFER_SIZE, &constants, sizeof(constants));

    m_frames[frameIndex].colorSpace = colorSpace;
    m_frames[frameIndex].colorRange = colorRange;
    m_frames[frameIndex].colorTrc = colorTrc;
    m_frames[frameIndex].pixelFormat = pixelFormat;

    return S_OK;
}

HRESULT CD3D12Renderer::CompileShader(const std::wstring& filename, const char* entryPoint, const char* target, ComPtr<ID3DBlob>& shaderBlob)
{
    UINT compileFlags = 0;

#if defined(_DEBUG)
    compileFlags |= D3DCOMPILE_DEBUG;
    compileFlags |= D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    compileFlags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

    ComPtr<ID3DBlob> errorBlob;
    HRESULT hr = D3DCompileFromFile(filename.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entryPoint, target, compileFlags, 0, &shaderBlob, &errorBlob);
    if (FAILED(hr))
    {
        if (errorBlob)
            OutputDebugStringA(static_cast<const char*>(errorBlob->GetBufferPointer()));

        return hr;
    }

    return S_OK;
}

HRESULT CD3D12Renderer::CreateVideoSrvHeap()
{
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    desc.NumDescriptors = 2;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;

    HRESULT hr = m_device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_videoSrvHeap));
    if (FAILED(hr))
        return hr;

    // Get CPU descriptor handles
    m_videoYSrvHandle = m_videoSrvHeap->GetCPUDescriptorHandleForHeapStart();

    m_videoUVSrvHandle = m_videoYSrvHandle;
    const UINT descriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_videoUVSrvHandle.ptr += descriptorSize;

    return S_OK;
}

HRESULT CD3D12Renderer::CreateVideoTexture(UINT width, UINT height)
{
    if (width == 0 || height == 0)
        return E_INVALIDARG;

    if (m_videoUploadBuffer)
    {
        if (m_mappedVideoData)
        {
            m_videoUploadBuffer->Unmap(0, nullptr);
            m_mappedVideoData = nullptr;
        }
        m_videoUploadBuffer.Reset();
    }
    m_videoTexture.Reset();

    D3D12_RESOURCE_DESC textureDesc{};
    textureDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    textureDesc.Width = width;
    textureDesc.Height = height;
    textureDesc.DepthOrArraySize = 1;
    textureDesc.MipLevels = 1;
    textureDesc.Format = VIDEO_TEXTURE_FORMAT;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    textureDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

    HRESULT hr = m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_videoTexture));
    if (FAILED(hr))
        return hr;

    // Calculate the required upload buffer size and layout
    m_device->GetCopyableFootprints(&textureDesc, 0, 2, 0, m_videoFootprints, m_videoNumRows, m_videoRowSizes, &m_videoUploadBufferSize);

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;

    D3D12_RESOURCE_DESC bufferDesc{};
    bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bufferDesc.Width = m_videoUploadBufferSize;
    bufferDesc.Height = 1;
    bufferDesc.DepthOrArraySize = 1;
    bufferDesc.MipLevels = 1;
    bufferDesc.SampleDesc.Count = 1;
    bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    hr = m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_videoUploadBuffer));
    if (FAILED(hr))
    {
        m_videoTexture.Reset();
        return hr;
    }

    // Map upload buffer
    D3D12_RANGE readRange{ 0, 0 };
    hr = m_videoUploadBuffer->Map(0, &readRange, reinterpret_cast<void**>(&m_mappedVideoData));
    if (FAILED(hr))
        return hr;

    m_videoTexturesInShaderState = false;

    return S_OK;
}

D3D12_VIEWPORT CD3D12Renderer::CalculateViewport()
{
    D3D12_VIEWPORT viewport{};

    if (m_windowWidth == 0 || m_windowHeight == 0 || m_videoWidth == 0 || m_videoHeight == 0)
        return viewport;

    const float scale = std::min(static_cast<float>(m_windowWidth) / m_videoWidth, static_cast<float>(m_windowHeight) / m_videoHeight);
    const float displayWidth = m_videoWidth * scale;
    const float displayHeight = m_videoHeight * scale;

    viewport.TopLeftX = (m_windowWidth - displayWidth) / 2.0f;
    viewport.TopLeftY = (m_windowHeight - displayHeight) / 2.0f;
    viewport.Width = displayWidth;
    viewport.Height = displayHeight;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;

    return viewport;
}

HRESULT CD3D12Renderer::CopyVideoPlanesToGpu()
{
    HRESULT hr = m_uploadCommandAllocator->Reset();
    if (FAILED(hr))
        return hr;

    hr = m_uploadCommandList->Reset(m_uploadCommandAllocator.Get(), nullptr);
    if (FAILED(hr))
        return hr;

    // Transition video texture from PIXEL_SHADER_RESOURCE to COPY_DEST
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = m_videoTexture.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;

    if (m_videoTexturesInShaderState)
    {
        m_uploadCommandList->ResourceBarrier(1, &barrier);
    }

    // Copy upload buffer to texture
    for (UINT plane = 0; plane < 2; ++plane)
    {
        // Source: Upload Buffer
        D3D12_TEXTURE_COPY_LOCATION srcLocation{};
        srcLocation.pResource = m_videoUploadBuffer.Get();
        srcLocation.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLocation.PlacedFootprint = m_videoFootprints[plane];

        // Destination: Video Texture
        D3D12_TEXTURE_COPY_LOCATION dstLocation{};
        dstLocation.pResource = m_videoTexture.Get();
        dstLocation.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLocation.SubresourceIndex = plane;

        m_uploadCommandList->CopyTextureRegion(&dstLocation, 0, 0, 0, &srcLocation, nullptr);
    }

    // Transition video texture to PIXEL_SHADER_RESOURCE
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    m_uploadCommandList->ResourceBarrier(1, &barrier);

    hr = m_uploadCommandList->Close();
    if (FAILED(hr))
        return hr;

    ID3D12CommandList* lists[] = { m_uploadCommandList.Get() };
    m_commandQueue->ExecuteCommandLists(1, lists);

    m_videoTexturesInShaderState = true;

    // Signal GPU
    m_uploadFenceValue = SignalGpu();
    if (m_uploadFenceValue == 0)
        return E_FAIL;

    return S_OK;
}

HRESULT CD3D12Renderer::WaitForFence(UINT64 fenceValue)
{
    if (m_fence->GetCompletedValue() >= fenceValue)
        return S_OK;

    HRESULT hr = m_fence->SetEventOnCompletion(fenceValue, m_fenceEvent.get());
    if (FAILED(hr))
        return hr;

    DWORD result = WaitForSingleObject(m_fenceEvent.get(), INFINITE);
    if (result != WAIT_OBJECT_0)
        return HRESULT_FROM_WIN32(result == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE);

    return S_OK;
}

HRESULT CD3D12Renderer::WaitForGpu()
{
    if (!m_commandQueue || !m_fence)
        return E_FAIL;

    const UINT64 fenceValue = ++m_nextFenceValue;

    HRESULT hr = m_commandQueue->Signal(m_fence.Get(), fenceValue);
    if (FAILED(hr))
        return hr;

    if (m_fence->GetCompletedValue() < fenceValue)
    {
        hr = m_fence->SetEventOnCompletion(fenceValue, m_fenceEvent.get());
        if (FAILED(hr))
            return hr;

        const DWORD waitResult = WaitForSingleObject(m_fenceEvent.get(), INFINITE);

        if (waitResult != WAIT_OBJECT_0)
            return HRESULT_FROM_WIN32(waitResult == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE);
    }

    return S_OK;
}

UINT64 CD3D12Renderer::SignalGpu()
{
    const UINT64 fenceValue = ++m_nextFenceValue;

    HRESULT hr = m_commandQueue->Signal(m_fence.Get(), fenceValue);
    if (FAILED(hr))
    {
        // Handle error appropriately
        return 0;
    }

    return fenceValue;
}
