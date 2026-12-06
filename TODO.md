# 1. 分析

# ADR-000N: Introduce D3D12 as the Primary Video Rendering Backend with GDI Fallback

- **Status:** Proposed
- **Date:** 
- **Superseded:** No
- **Proposed to Supersede:** None
- **Decision Makers:** [Names or team]

## Context and Problem Statement

The video player requires a rendering backend to display decoded video frames efficiently and reliably across different Windows environments.

The rendering solution needs to provide good rendering performance, sufficient control over GPU resources, and compatibility with systems that do not support Direct3D 12 (D3D12).

Several rendering technologies were considered, including Direct3D 11 (D3D11), Direct3D 12, SDL2/SDL3, and GDI.

D3D11 and D3D12 both provide GPU-accelerated rendering capabilities. However, D3D12 offers more explicit control over GPU resource management, command submission, and synchronisation, providing greater flexibility when designing and extending the rendering pipeline.

SDL2/SDL3 provides a higher-level abstraction for windowing and rendering. However, some of its windowing and rendering operations have main-thread execution requirements, which conflict with the existing threading model of the player.

GDI provides a basic rendering mechanism with broad Windows compatibility, but does not offer the same GPU rendering capabilities as D3D12.

Therefore, a rendering architecture is needed that uses a modern graphics API as the primary backend while maintaining compatibility with systems where D3D12 is unavailable.

## Decision Drivers

- **Rendering Performance:** Minimise CPU overhead and make efficient use of GPU resources during video rendering.
- **GPU Resource Management:** Provide sufficient control over GPU resource lifetimes, command submission, and synchronisation.
- **Flexibility and Extensibility:** Provide a flexible foundation for future rendering enhancements.
- **Compatibility:** Maintain video playback support on systems where D3D12 is unavailable.
- **Threading Compatibility:** Ensure the rendering backend is compatible with the player's existing threading model and public API.
- **Maintainability:** Keep rendering implementations sufficiently independent to support different rendering backends.

## Considered Options

- **Option 1: D3D11**
  - Pros:
    - Provides GPU-accelerated rendering capabilities.
    - Offers a mature and well-established graphics API.
    - Has a relatively simple programming model with less explicit resource and synchronisation management.
    - Reduces implementation complexity compared with D3D12.
  - Cons:
    - Provides less explicit control over GPU resource management, command submission, and synchronisation.
    - Relies more heavily on the graphics runtime and driver to manage GPU operations.
    - Offers less flexibility for fine-grained control over GPU resource lifetimes and execution.

  - **Reason for Rejection:** D3D11 was not selected because the project preferred a lower-level graphics API that provides more explicit control over GPU resources, command submission, and synchronisation. Although D3D12 introduces additional implementation complexity, it provides greater flexibility and control over the rendering pipeline and offers a more suitable foundation for future rendering enhancements.

- **Option 2: SDL2/SDL3**
  - Pros:
    - Provides cross-platform windowing and rendering capabilities.
    - Offers an abstraction layer over different graphics APIs.
    - Reduces the need to implement low-level rendering functionality directly.
  - Cons:
    - Many SDL2/SDL3 functions, particularly those related to window management and rendering, require execution on the main thread.
    - The public player API functions are not guaranteed to be called from the main thread. This makes SDL's main-thread requirements incompatible with the player's existing threading model.
    - Satisfying these requirements would require additional thread synchronisation and dispatching operations to the main thread, introducing unnecessary complexity.

  - **Reason for Rejection:** SDL2/SDL3 was not adopted because its main-thread requirements conflict with the player's threading model and the execution context of its public API functions.

- **Option 3: D3D12 Only**
  - Pros:
    - Provides a modern and efficient GPU rendering pipeline.
    - Offers explicit control over GPU resource management, command submission, and synchronisation.
    - Provides greater flexibility for future rendering enhancements.
    - Avoids maintaining multiple rendering implementations.
  - Cons:
    - Requires D3D12 support from the operating system and graphics hardware.
    - Video playback may not be available on systems that cannot initialise the D3D12 rendering backend.

- **Option 4: GDI Only**
  - Pros:
    - Provides broad compatibility across Windows systems.
    - Does not require D3D12 support.
    - Uses a relatively straightforward rendering mechanism.
  - Cons:
    - Does not provide the same GPU rendering capabilities as D3D12.
    - May introduce additional CPU overhead when processing and displaying video frames.
    - Is less suitable for efficient rendering of high-resolution video.

- **Option 5: D3D12 with GDI Fallback**
  - Pros:
    - Uses D3D12 as the primary rendering backend to provide GPU-accelerated rendering.
    - Maintains compatibility through GDI on systems where D3D12 is unavailable.
    - Allows the player to select the rendering backend based on system capabilities.
    - Provides a balance between rendering performance and system compatibility.
  - Cons:
    - Requires maintaining two rendering implementations.
    - Introduces additional complexity in backend initialisation and selection.
    - Requires handling differences in frame formats and resource management between the two backends.

## Decision Outcome

Chosen option: **Option 5 – D3D12 with GDI Fallback**.

D3D12 will be used as the primary video rendering backend.

D3D12 was selected over D3D11 because it provides more explicit control over GPU resource management, command submission, and synchronisation. This offers greater flexibility when designing and extending the rendering pipeline, despite the additional implementation complexity.

During player initialisation, the application will attempt to initialise the D3D12 rendering backend. If D3D12 is unavailable or the backend cannot be initialised successfully, the application will fall back to the GDI rendering backend.

The GDI backend will provide basic video rendering functionality to maintain compatibility with systems that cannot use D3D12.

This approach provides a balance between rendering performance, architectural flexibility, and playback compatibility across different Windows environments.

## Accepted Risks

- Maintaining two rendering backends increases implementation and maintenance costs.
- The GDI backend may have higher CPU utilisation and lower rendering performance compared with D3D12, particularly for high-resolution video.
- Differences in resource handling and frame formats between the two backends may require additional frame conversion or copying.
- D3D12 requires more explicit resource and synchronisation management, increasing implementation complexity and the potential for resource management errors.
- The GDI backend will not provide the same level of GPU acceleration and rendering efficiency as D3D12.

## References

- **Epic/Requirements:** [Optional – Link to JIRA requirements]
- **Technical Design:** [Optional – Link to video player rendering architecture documentation]

# 2. TODO

## 2.1 使用 Frame pool 来实现

``` C++
DecodeThread()
{
    while (!stopToken.stop_requested())
    {
        // Decode YUV frame
        AVFrame* yuvFrame = ...;

        // Acquire RGB frame from pool
        FramePtr rgbFrame = m_rgbFramePool.Acquire();

        // YUV -> RGB
        ConvertYuvToRgb(yuvFrame, rgbFrame.get());

        // Push RGB frame to queue
        m_videoFrameQueue.Push(std::move(rgbFrame));
    }
}
```
