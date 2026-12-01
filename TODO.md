# 1. 分析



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
