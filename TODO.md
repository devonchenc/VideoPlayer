# 1. 分析

## Analysis of RTSP Timestamp Inaccuracy

Inaccurate timestamps from an RTSP server can cause two different scenarios, depending on whether the PTS interval is shorter or longer than the actual frame interval.

### 1. PTS Interval Is Shorter Than the Actual Frame Interval

This was the cause of the freezing issue in the initial version of the player.

The player has a late-frame detection mechanism. Since the PTS advances more slowly than the actual system clock, each frame gradually falls further behind the Master Clock. As the difference continues to increase, it eventually exceeds the configured late-frame threshold. At that point, all subsequent frames are considered too late and get dropped, causing the player to freeze.

One possible solution is to stop relying on the system clock and instead trust the PTS, scheduling frame rendering entirely based on PTS timestamps.

However, since the PTS interval is shorter than the actual frame interval, the player consumes frames faster than they are produced. This eventually causes the video frame queue to become empty.

As a result, **the player loses its buffering headroom**. The queue normally maintains a certain number of buffered frames to absorb network jitter and variations in decoding time. Once this buffer is depleted, even occasional delays in network transmission or decoding can directly result in visible playback stuttering.

### 2. PTS Interval Is Longer Than the Actual Frame Interval

In this scenario, the PTS timeline advances too slowly compared to real time.

If the player schedules rendering based on PTS, it consumes frames more slowly than they are produced. Consequently, the video frame queue gradually accumulates frames.

Over time, this causes playback to fall increasingly behind the camera's live feed, resulting in continuously increasing Live Latency.

### Conclusion

**When the RTSP timestamps are inaccurate, blindly trusting either the PTS or the system clock can lead to problems.**

- Relying entirely on the system clock can cause frames to be incorrectly identified as late and continuously dropped.
- Relying entirely on PTS can cause buffer depletion or buffer accumulation, depending on the direction of the timestamp error.

Therefore, neither approach alone is sufficient to guarantee both smooth playback and stable Live Latency.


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
