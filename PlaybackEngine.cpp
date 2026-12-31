#include "PlaybackEngine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <libavutil/hwcontext_d3d11va.h>
#include "PlayerGlobalContext.h"

namespace
{
    constexpr unsigned int BASE_DELAY_SECONDS = 1;
    constexpr unsigned int MAX_DELAY_SECONDS = 15;
    constexpr unsigned int MAX_RECONNECT_BACKOFF_EXPONENT = 4;
    constexpr double DEFAULT_VIDEO_FRAME_RATE = 30.0;
    constexpr double DEFAULT_VIDEO_FRAME_DURATION = 1.0 / DEFAULT_VIDEO_FRAME_RATE;
    constexpr std::chrono::duration<double> END_OF_STREAM_THRESHOLD_SECONDS{ 1.0 };
    constexpr long MIN_PLAYBACK_SPEED = -5;
    constexpr long MAX_PLAYBACK_SPEED = 5;
}

CPlaybackEngine::CPlaybackEngine()
{
}

CPlaybackEngine::~CPlaybackEngine()
{
    Shutdown();
}

bool CPlaybackEngine::Initialize()
{
    Shutdown();

    if (!m_videoFrameEvent)
    {
        m_videoFrameEvent.reset(CreateEvent(nullptr, TRUE, FALSE, nullptr));
        if (!m_videoFrameEvent)
            return false;
    }

    if (!m_stateChangedEvent)
    {
        m_stateChangedEvent.reset(CreateEvent(nullptr, FALSE, FALSE, nullptr));
        if (!m_stateChangedEvent)
            return false;
    }

    m_decodedFrame.reset(av_frame_alloc());
    if (!m_decodedFrame)
        return false;

    m_videoPacketQueue.Reset();
    m_videoFrameQueue.Reset();

    m_videoNextPts = 0.0;
    m_videoNextPtsValid = false;
    m_videoClockStarted = false;

    return true;
}

void CPlaybackEngine::Shutdown()
{
    m_stopSource.request_stop();

    m_videoPacketQueue.Close();
    m_videoFrameQueue.Close();

    if (m_demuxThread.joinable())
        m_demuxThread.join();

    if (m_videoDecodeThread.joinable())
        m_videoDecodeThread.join();

    m_videoCodecContext.reset();
    m_formatContext.reset();

    m_videoAVStream = nullptr;
    m_videoStreamIndex = -1;
    m_videoNextPts = 0.0;
    m_videoNextPtsValid = false;
    m_videoClockStarted = false;
}

bool CPlaybackEngine::PlayLive(const std::string& url)
{
    if (!Initialize())
        return false;

    {
        std::lock_guard lock(m_membersMutex);

        m_url = url;
        m_streamType = StreamType::Live;
        m_playbackState = PlaybackState::Playing;
    }

    SetEvent(m_stateChangedEvent.get());

    StartThreads();

    return true;
}

bool CPlaybackEngine::PlayRecorded(const std::string& url, std::chrono::duration<double> recordedDuration)
{
    if (!Initialize())
        return false;

    {
        std::lock_guard lock(m_membersMutex);

        m_url = url;
        m_streamType = StreamType::Recorded;
        m_recordedDuration = recordedDuration;
        m_playbackState = PlaybackState::Playing;
    }

    SetEvent(m_stateChangedEvent.get());

    StartThreads();

    return true;
}

bool CPlaybackEngine::PlayFile(const std::string& url)
{
    if (!Initialize())
        return false;

    {
        std::lock_guard lock(m_membersMutex);

        m_url = url;
        m_streamType = StreamType::File;
        m_playbackState = PlaybackState::Playing;
    }

    SetEvent(m_stateChangedEvent.get());

    StartThreads();

    return true;
}

void CPlaybackEngine::PlayStop()
{
    m_playbackState = PlaybackState::Stopped;
    SetEvent(m_stateChangedEvent.get());
}

void CPlaybackEngine::PlayPause()
{
    if (m_streamType == StreamType::Live)
    {
        m_videoFrameQueue.SetDropOldestWhenFull(true);
    }
    else if (m_streamType == StreamType::Recorded)
    {
        m_pauseRequested = true;
        return;
    }
    else
    {
        PauseMasterClock();
    }

    m_playbackState = PlaybackState::Paused;
    SetEvent(m_stateChangedEvent.get());
}

void CPlaybackEngine::PlayResume()
{
    if (m_streamType == StreamType::Live)
    {
        m_videoFrameQueue.Clear();
        m_videoFrameQueue.SetDropOldestWhenFull(false);
    }
    else if (m_streamType == StreamType::Recorded)
    {
        {
            std::lock_guard lock(m_pauseMutex);
            m_resumeRequested = true;
        }

        m_pauseCondition.notify_all();

        return;
    }
    else
    {
        ResumeMasterClock();
    }

    m_playbackState = PlaybackState::Playing;
    SetEvent(m_stateChangedEvent.get());
}

void CPlaybackEngine::SetPlaybackSpeed(long playSpeed)
{
    if (playSpeed < MIN_PLAYBACK_SPEED || playSpeed > MAX_PLAYBACK_SPEED)
        return;

    const double currentPts = GetMasterClock();
    UpdateMasterClock(currentPts);

    m_playSpeed = playSpeed;
}

double CPlaybackEngine::GetPlaybackSpeedFactor() const
{
    constexpr std::array<double, MAX_PLAYBACK_SPEED - MIN_PLAYBACK_SPEED + 1> playbackRates =
    {
        0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0
    };

    return playbackRates[m_playSpeed - MIN_PLAYBACK_SPEED];
}

void CPlaybackEngine::StartThreads()
{
    m_stopSource = std::stop_source{};
    const std::stop_token token = m_stopSource.get_token();
    m_demuxThread = std::jthread([this, token]() { DemuxThread(token); });
}

void CPlaybackEngine::DemuxThread(std::stop_token stopToken)
{
    std::uint32_t reconnectAttempt = 0;

    while (!stopToken.stop_requested())
    {
        const std::chrono::steady_clock::time_point sessionStart = std::chrono::steady_clock::now();

        m_playbackState = PlaybackState::Playing;

        const SessionResult result = RunSession(stopToken);
        if (result == SessionResult::EndOfStream || result == SessionResult::Stopped)
            break;

        CleanupSession();

        if (stopToken.stop_requested())
            break;

        m_playbackState = PlaybackState::Reconnecting;

        // Wait before reconnecting
        if (std::chrono::steady_clock::now() - sessionStart >= std::chrono::seconds(MAX_DELAY_SECONDS))
            reconnectAttempt = 0;

        if (!WaitForReconnect(stopToken, reconnectAttempt++))
            break;

        SetEvent(m_stateChangedEvent.get());
    }

    m_videoPacketQueue.Close();
}

SessionResult CPlaybackEngine::RunSession(std::stop_token stopToken)
{
    if (!OpenInputStream(m_url))
        return SessionResult::InitializationFailed;

    if (!OpenVideoDecoder())
        return SessionResult::InitializationFailed;

    // Start video decode thread
    m_videoDecodeThread = std::jthread([this, stopToken]() { VideoDecodeThread(stopToken); });

    while (!stopToken.stop_requested())
    {
        if (m_pauseRequested.exchange(false))
        {
            const int pauseResult = av_read_pause(m_formatContext.get());
            if (pauseResult < 0)
            {
                LogFFmpegError("av_read_pause", pauseResult);
                return SessionResult::ConnectionLost;
            }

            PauseMasterClock();
            m_playbackState = PlaybackState::Paused;
            SetEvent(m_stateChangedEvent.get());

            if (!WaitForResume(stopToken))
                return SessionResult::Stopped;

            const int resumeResult = av_read_play(m_formatContext.get());
            if (resumeResult < 0)
            {
                LogFFmpegError("av_read_play", resumeResult);
                return SessionResult::ConnectionLost;
            }

            ResumeMasterClock();
            m_playbackState = PlaybackState::Playing;
            SetEvent(m_stateChangedEvent.get());
        }

        PacketPtr packet(av_packet_alloc());
        if (!packet)
            return SessionResult::InitializationFailed;

        const int result = av_read_frame(m_formatContext.get(), packet.get());

        if (result < 0)
        {
            if (stopToken.stop_requested())
                return SessionResult::Stopped;

            if (result == AVERROR_EXIT && m_pauseRequested)
                continue;
            else if (result == AVERROR_EOF)
            {
                return (m_streamType == StreamType::Live) ? SessionResult::ConnectionLost : SessionResult::EndOfStream;
            }
            else if (result == AVERROR(ETIMEDOUT) && m_streamType == StreamType::Recorded)
            {
                // For recorded playback, read timeout near the expected end is treated as EndOfStream, otherwise it is treated as ConnectionLost
                const std::chrono::duration<double> ptsElapsed(m_videoNextPts - m_videoClockBasePts);

                return (m_recordedDuration - ptsElapsed < END_OF_STREAM_THRESHOLD_SECONDS) ? SessionResult::EndOfStream : SessionResult::ConnectionLost;
            }
            else
            {
                LogFFmpegError("av_read_frame", result);
                return SessionResult::ConnectionLost;
            }
        }

        if (m_pauseRequested)
            continue;

        if (packet->stream_index == m_videoStreamIndex)
        {
            if (!m_videoPacketQueue.Push(std::move(packet), stopToken))
            {
                if (stopToken.stop_requested())
                    return SessionResult::Stopped;

                return SessionResult::ConnectionLost;
            }
        }
    }

    return SessionResult::Stopped;
}

void CPlaybackEngine::CleanupSession()
{
    // Close the packet queue to wake up the decode thread
    m_videoPacketQueue.Close();

    // Wait for the decode thread to exit
    if (m_videoDecodeThread.joinable())
        m_videoDecodeThread.join();

    // Clear remaining queued packets and frames
    m_videoPacketQueue.Reset();
    m_videoFrameQueue.Reset();
    m_videoCodecContext.reset();
    m_formatContext.reset();

    m_videoAVStream = nullptr;
    m_videoStreamIndex = -1;
    m_videoNextPts = 0.0;
    m_videoNextPtsValid = false;
    m_videoClockStarted = false;
}

bool CPlaybackEngine::WaitForReconnect(std::stop_token stopToken, std::uint32_t attempt)
{
    const unsigned int exponent = std::min(attempt, MAX_RECONNECT_BACKOFF_EXPONENT);
    const unsigned int delay = std::min(BASE_DELAY_SECONDS * (1u << exponent), MAX_DELAY_SECONDS);

    std::wstring str = std::format(L"Scheduling reconnect attempt {} in {} seconds.\n", attempt + 1, delay);
    OutputDebugString(str.c_str());

    std::unique_lock lock(m_reconnectMutex);

    m_reconnectCondition.wait_for(lock, stopToken, std::chrono::seconds(delay), [] { return false; });

    return !stopToken.stop_requested();
}

bool CPlaybackEngine::WaitForResume(std::stop_token stopToken)
{
    std::unique_lock lock(m_pauseMutex);

    const bool resumed = m_pauseCondition.wait(lock, stopToken, [this]() { return m_resumeRequested; });

    if (!resumed || stopToken.stop_requested())
        return false;

    m_resumeRequested = false;

    return true;
}

void CPlaybackEngine::VideoDecodeThread(std::stop_token stopToken)
{
    PacketPtr packet;

    while (!stopToken.stop_requested() && m_videoPacketQueue.Pop(packet, stopToken))
    {
        if (!DecodeVideoPacket(packet.get(), stopToken))
        {
            OutputDebugString(L"Video decoding failed.\n");
            break;
        }
        packet.reset();
    }

    if (!stopToken.stop_requested())
        FlushVideoDecoder(stopToken);

    SetEvent(m_videoFrameEvent.get());
}

bool CPlaybackEngine::OpenInputStream(const std::string& url)
{
    AVFormatContext* rawFormat = avformat_alloc_context();
    if (!rawFormat)
    {
        OutputDebugString(L"avformat_alloc_context failed.\n");
        return false;
    }

    rawFormat->interrupt_callback.callback = &CPlaybackEngine::InterruptCallback;
    rawFormat->interrupt_callback.opaque = this;

    AVDictionary* options = nullptr;
    av_dict_set(&options, "rtsp_transport", "tcp", 0);
    av_dict_set(&options, "timeout", "5000000", 0);
    av_dict_set(&options, "probesize", "10000000", 0);
    av_dict_set(&options, "analyzeduration", "5000000", 0);

    const int openResult = avformat_open_input(&rawFormat, url.c_str(), nullptr, &options);
    av_dict_free(&options);

    if (openResult < 0)
    {
        LogFFmpegError("avformat_open_input", openResult);
        if (rawFormat)
            avformat_free_context(rawFormat);
        return false;
    }

    m_formatContext.reset(rawFormat);

    int result = avformat_find_stream_info(m_formatContext.get(), nullptr);
    if (result < 0)
    {
        LogFFmpegError("avformat_find_stream_info", result);
        return false;
    }

    m_videoStreamIndex = av_find_best_stream(m_formatContext.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (m_videoStreamIndex < 0)
    {
        OutputDebugString(L"The input has no decodable video stream.\n");
        return false;
    }

    m_videoAVStream = m_formatContext->streams[m_videoStreamIndex];

    // Use one common timestamp origin for stream
    if (m_formatContext->start_time != AV_NOPTS_VALUE)
    {
        m_timestampOrigin = static_cast<double>(m_formatContext->start_time) / AV_TIME_BASE;
    }
    else
    {
        double earliest = std::numeric_limits<double>::max();

        for (unsigned int i = 0; i < m_formatContext->nb_streams; ++i)
        {
            const AVStream* stream = m_formatContext->streams[i];
            if (stream->start_time == AV_NOPTS_VALUE)
                continue;

            const double start = static_cast<double>(stream->start_time) * av_q2d(stream->time_base);
            earliest = std::min(earliest, start);
        }

        m_timestampOrigin = (earliest == std::numeric_limits<double>::max()) ? 0.0 : earliest;
    }

    return true;
}

bool CPlaybackEngine::OpenVideoDecoder()
{
    const AVCodecParameters* codecpar = m_videoAVStream->codecpar;
    const AVCodec* codec = avcodec_find_decoder(codecpar->codec_id);
    if (!codec)
    {
        OutputDebugString(L"Video decoder not found.\n");
        return false;
    }

    // Check whether the decoder supports D3D11VA
    const AVCodecHWConfig* hwConfig = nullptr;

    for (int i = 0; ; ++i)
    {
        hwConfig = avcodec_get_hw_config(codec, i);

        if (!hwConfig)
            break;

        if (hwConfig->device_type == AV_HWDEVICE_TYPE_D3D11VA && hwConfig->pix_fmt == AV_PIX_FMT_D3D11 &&
            (hwConfig->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
        {
            break;
        }

        hwConfig = nullptr;
    }

    if (!hwConfig)
    {
        OutputDebugString(L"D3D11VA is not supported by this decoder. Using software decoding.\n");
        return OpenSoftwareVideoDecoder();
    }

    CPlayerGlobalContext& context = CPlayerGlobalContext::GetInstance();
    if (!context.IsD3D11Available() || !context.IsD3D11VideoDeviceAvailable())
    {
        OutputDebugString(L"D3D11 video decoding is not available. Using software decoding.\n");
        return OpenSoftwareVideoDecoder();
    }

    // Check D3D11 video decode capabilities
    if (!context.IsD3D11VideoDecodeSupported(codecpar->codec_id, codecpar->profile, codecpar->width, codecpar->height))
    {
        OutputDebugString(L"D3D11 video decoding is not supported for the current stream. Using software decoding.\n");
        return OpenSoftwareVideoDecoder();
    }

    AVBufferRef* hwDeviceContext = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!hwDeviceContext)
    {
        OutputDebugString(L"Failed to allocate hardware device context.\n");
        return OpenSoftwareVideoDecoder();
    }

    AVHWDeviceContext* deviceContext = reinterpret_cast<AVHWDeviceContext*>(hwDeviceContext->data);
    AVD3D11VADeviceContext* d3d11vaContext = reinterpret_cast<AVD3D11VADeviceContext*>(deviceContext->hwctx);

    deviceContext->free = FreeD3D11VADeviceContext;
    d3d11vaContext->device = context.GetD3D11Device().Get();
    d3d11vaContext->device->AddRef();
    d3d11vaContext->MiscFlags |= D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

    int result = av_hwdevice_ctx_init(hwDeviceContext);
    if (result < 0)
    {
        OutputDebugString(L"Failed to initialize hardware device context.\n");
        av_buffer_unref(&hwDeviceContext);
        return OpenSoftwareVideoDecoder();
    }

    // Allocate hardware decoder context
    AVCodecContext* raw = avcodec_alloc_context3(codec);
    if (!raw)
    {
        av_buffer_unref(&hwDeviceContext);
        return OpenSoftwareVideoDecoder();
    }

    m_videoCodecContext.reset(raw);

    result = avcodec_parameters_to_context(m_videoCodecContext.get(), codecpar);
    if (result < 0)
    {
        LogFFmpegError("avcodec_parameters_to_context(video)", result);

        av_buffer_unref(&hwDeviceContext);
        m_videoCodecContext.reset();

        return OpenSoftwareVideoDecoder();
    }

    // Configure hardware decoding
    m_videoCodecContext->hw_device_ctx = av_buffer_ref(hwDeviceContext);
    m_videoCodecContext->get_format = GetD3D11Format;
    av_buffer_unref(&hwDeviceContext);

    if (!m_videoCodecContext->hw_device_ctx)
    {
        m_videoCodecContext.reset();
        return OpenSoftwareVideoDecoder();
    }

    // Open decoder
    result = avcodec_open2(m_videoCodecContext.get(), codec, nullptr);
    if (result < 0)
    {
        LogFFmpegError("avcodec_open2(D3D11VA)", result);

        m_videoCodecContext.reset();

        OutputDebugString(L"D3D11VA initialization failed. Falling back to software decoding.\n");
        return OpenSoftwareVideoDecoder();
    }

    OutputDebugString(L"D3D11VA hardware decoding is supported and enabled.\n");

    m_d3d11vaEnabled = true;

    return true;
}

bool CPlaybackEngine::OpenSoftwareVideoDecoder()
{
    const AVCodec* codec = avcodec_find_decoder(m_videoAVStream->codecpar->codec_id);
    if (!codec)
    {
        OutputDebugString(L"Video decoder not found.\n");
        return false;
    }

    AVCodecContext* raw = avcodec_alloc_context3(codec);
    if (!raw)
        return false;

    m_videoCodecContext.reset(raw);

    int result = avcodec_parameters_to_context(m_videoCodecContext.get(), m_videoAVStream->codecpar);
    if (result < 0)
    {
        LogFFmpegError("avcodec_parameters_to_context(video)", result);
        return false;
    }

    m_videoCodecContext->thread_count = 0;
    m_videoCodecContext->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;

    result = avcodec_open2(m_videoCodecContext.get(), codec, nullptr);
    if (result < 0)
    {
        LogFFmpegError("avcodec_open2(video)", result);
        return false;
    }

    return true;
}

bool CPlaybackEngine::HandleVideoDecodeError(int error, const AVPacket* packet, std::stop_token stopToken)
{
    if (!ShouldFallbackToSoftware(error))
        return false;

    if (!FallbackToSoftwareDecoder())
        return false;

    // Wait for the next keyframe before resuming decoding
    m_waitingForKeyFrame = true;

    if (!(packet->flags & AV_PKT_FLAG_KEY))
        return true;

    // Resume decoding from the keyframe
    m_waitingForKeyFrame = false;

    return DecodeVideoPacket(packet, stopToken);
}

bool CPlaybackEngine::ShouldFallbackToSoftware(int error) const
{
    if (!m_d3d11vaEnabled)
        return false;

    if (error == AVERROR(EAGAIN) || error == AVERROR_EOF)
        return false;

    switch (error)
    {
    case AVERROR(EIO):
    case AVERROR(ENODEV):
    case AVERROR_INVALIDDATA:
    case AVERROR_EXTERNAL:
        return true;
    default:
        return false;
    }
}

bool CPlaybackEngine::FallbackToSoftwareDecoder()
{
    if (!m_d3d11vaEnabled)
        return false;

    OutputDebugString(L"D3D11VA decoding failed. Switching to software decoding.\n");

    // Release the hardware decoder and its associated resources
    m_videoCodecContext.reset();
    m_d3d11vaEnabled = false;
    m_waitingForKeyFrame = true;

    if (!OpenSoftwareVideoDecoder())
    {
        OutputDebugString(L"Failed to initialize software video decoder.\n");
        return false;
    }

    return true;
}

/* static */ AVPixelFormat CPlaybackEngine::GetD3D11Format(AVCodecContext* context, const AVPixelFormat* pixelFormats)
{
    for (const AVPixelFormat* p = pixelFormats; *p != AV_PIX_FMT_NONE; ++p)
    {
        if (*p == AV_PIX_FMT_D3D11)
            return AV_PIX_FMT_D3D11;
    }

    return AV_PIX_FMT_NONE;
}

/* static */ void CPlaybackEngine::FreeD3D11VADeviceContext(AVHWDeviceContext* deviceCtx)
{
    AVD3D11VADeviceContext* d3d11vaContext = static_cast<AVD3D11VADeviceContext*>(deviceCtx->hwctx);
    if (d3d11vaContext->device)
    {
        d3d11vaContext->device->Release();
        d3d11vaContext->device = nullptr;
    }
}

/* static */ int CPlaybackEngine::InterruptCallback(void* opaque)
{
    if (!opaque)
        return 0;

    CPlaybackEngine* engine = static_cast<CPlaybackEngine*>(opaque);
    return engine->m_stopSource.stop_requested() || engine->m_pauseRequested;
}

/* static */ void CPlaybackEngine::LogFFmpegError(const char* operation, int error)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(error, buffer, sizeof(buffer));
    std::string str = std::format("{} failed: {}\n", operation, buffer);
    OutputDebugStringA(str.c_str());
}

bool CPlaybackEngine::DecodeVideoPacket(const AVPacket* packet, std::stop_token stopToken)
{
    // Wait for the next keyframe after switching decoders
    if (m_waitingForKeyFrame)
    {
        if (!(packet->flags & AV_PKT_FLAG_KEY))
            return true;

        m_waitingForKeyFrame = false;
    }

    auto receiveFrames = [this, &packet, &stopToken]() -> bool
        {
            int result = 0;
            if (ReceiveVideoFrames(stopToken, &result))
                return true;

            if (result < 0)
                return HandleVideoDecodeError(result, packet, stopToken);

            return false;
        };

    int result = avcodec_send_packet(m_videoCodecContext.get(), packet);
    if (result == AVERROR(EAGAIN))
    {
        if (!receiveFrames())
            return false;

        result = avcodec_send_packet(m_videoCodecContext.get(), packet);
    }

    if (result < 0)
    {
        LogFFmpegError("avcodec_send_packet(video)", result);

        if (m_d3d11vaEnabled)
            return HandleVideoDecodeError(result, packet, stopToken);

        return false;
    }

    return receiveFrames();
}

bool CPlaybackEngine::ReceiveVideoFrames(std::stop_token stopToken, int* receiveFrameResult)
{
    while (true)
    {
        av_frame_unref(m_decodedFrame.get());

        int result = avcodec_receive_frame(m_videoCodecContext.get(), m_decodedFrame.get());
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
            return true;

        if (result < 0)
        {
            LogFFmpegError("avcodec_receive_frame(video)", result);

            if (receiveFrameResult)
                *receiveFrameResult = result;

            return false;
        }

        double pts = NormalizeTimestamp(m_decodedFrame->best_effort_timestamp, m_videoAVStream->time_base);
        const AVRational frameRate = av_guess_frame_rate(m_formatContext.get(), m_videoAVStream, m_decodedFrame.get());

        double frameDuration = DEFAULT_VIDEO_FRAME_DURATION;
        if (frameRate.num > 0 && frameRate.den > 0)
            frameDuration = av_q2d(av_inv_q(frameRate));

        if (!std::isfinite(pts))
            pts = m_videoNextPtsValid ? m_videoNextPts : 0.0;

        m_videoNextPts = pts + frameDuration;
        m_videoNextPtsValid = true;

        FramePtr videoFrame(av_frame_alloc());
        if (!videoFrame)
            return false;

        if (!PrepareVideoFrame(m_decodedFrame.get(), videoFrame.get()))
            return false;

        if (!m_videoFrameQueue.Push(VideoFrame{ std::move(videoFrame), pts }, stopToken))
            return false;

        SetEvent(m_videoFrameEvent.get());
    }
}

bool CPlaybackEngine::PrepareVideoFrame(AVFrame* decodedFrame, AVFrame* videoFrame)
{
    CPlayerGlobalContext& context = CPlayerGlobalContext::GetInstance();

    if (decodedFrame->format == AV_PIX_FMT_D3D11)
    {
        if (context.IsD3D12Available())
        {
            UINT64* decodeFenceValue = static_cast<UINT64*>(av_mallocz(sizeof(UINT64)));
            if (!decodeFenceValue)
                return false;

            // Signal the shared fence after the D3D11VA decode commands have been submitted
            HRESULT hr = context.SignalDecodeComplete(m_videoCodecContext->hw_device_ctx, decodeFenceValue);
            if (FAILED(hr))
                return false;

            // Attach the decode fence value to the AVFrame so that it travels with the frame
            decodedFrame->opaque_ref = av_buffer_create(reinterpret_cast<uint8_t*>(decodeFenceValue), sizeof(UINT64),
                [](void* opaque, uint8_t* data) { av_free(data); }, nullptr, 0);

            if (!decodedFrame->opaque_ref)
            {
                av_free(decodeFenceValue);
                return false;
            }

            av_frame_move_ref(videoFrame, decodedFrame);
        }
        else
        {
            // Transfer hardware frame from GPU to CPU memory
            FramePtr softwareFrame(av_frame_alloc());
            if (!softwareFrame)
                return false;

            int result = av_hwframe_transfer_data(softwareFrame.get(), decodedFrame, 0);
            if (result < 0)
                return false;

            if (!ConvertFrame(softwareFrame.get(), videoFrame, AV_PIX_FMT_BGRA))
                return false;
        }
    }
    else
    {
        if (!ConvertFrame(decodedFrame, videoFrame, context.IsD3D12Available() ? AV_PIX_FMT_NV12 : AV_PIX_FMT_BGRA))
            return false;
    }

    return true;
}

bool CPlaybackEngine::FlushVideoDecoder(std::stop_token stopToken)
{
    int result = avcodec_send_packet(m_videoCodecContext.get(), nullptr);
    if (result == AVERROR(EAGAIN))
    {
        if (!ReceiveVideoFrames(stopToken))
            return false;

        result = avcodec_send_packet(m_videoCodecContext.get(), nullptr);
    }

    if (result < 0 && result != AVERROR_EOF)
    {
        LogFFmpegError("video decoder flush", result);
        return false;
    }

    return ReceiveVideoFrames(stopToken);
}

double CPlaybackEngine::NormalizeTimestamp(std::int64_t timestamp, AVRational timeBase) const
{
    if (timestamp == AV_NOPTS_VALUE)
        return std::numeric_limits<double>::quiet_NaN();
    else
        return static_cast<double>(timestamp) * av_q2d(timeBase) - m_timestampOrigin;
}

double CPlaybackEngine::GetMasterClock() const
{
    std::lock_guard lock(m_membersMutex);

    if (!m_videoClockStarted)
        return 0.0;

    if (m_clockPaused)
        return m_pausedClock;

    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_videoClockBaseTime).count();

    return m_videoClockBasePts + elapsed * GetPlaybackSpeedFactor();
}

void CPlaybackEngine::PauseMasterClock()
{
    std::lock_guard lock(m_membersMutex);

    if (!m_videoClockStarted || m_clockPaused)
        return;

    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_videoClockBaseTime).count();
    m_pausedClock = m_videoClockBasePts + elapsed;
    m_clockPaused = true;
}

void CPlaybackEngine::ResumeMasterClock()
{
    std::lock_guard lock(m_membersMutex);

    if (!m_videoClockStarted || !m_clockPaused)
        return;

    m_videoClockBasePts = m_pausedClock;
    m_videoClockBaseTime = std::chrono::steady_clock::now();
    m_clockPaused = false;
}

void CPlaybackEngine::UpdateMasterClock(double pts)
{
    std::lock_guard lock(m_membersMutex);

    m_videoClockBasePts = pts;
    m_videoClockBaseTime = std::chrono::steady_clock::now();
    m_videoClockStarted = true;
}

bool CPlaybackEngine::TryGetVideoFrame(VideoFrame& frame)
{
    bool result = m_videoFrameQueue.TryPop(frame);
    if (!result)
    {
        ResetEvent(m_videoFrameEvent.get());
        return false;
    }

    // Start video clock
    if (!m_videoClockStarted)
    {
        m_videoClockBasePts = frame.pts;
        m_videoClockBaseTime = std::chrono::steady_clock::now();
        m_videoClockStarted = true;
    }

    return true;
}

bool CPlaybackEngine::ConvertFrame(const AVFrame* srcFrame, AVFrame* dstFrame, AVPixelFormat dstFormat)
{
    if (!srcFrame || !dstFrame)
        return false;

    // Already in the requested format
    if (srcFrame->format == dstFormat)
    {
        int result = av_frame_ref(dstFrame, srcFrame);
        if (result < 0)
        {
            OutputDebugString(L"Failed to set up a reference to the source frame.\n");
            return false;
        }

        return true;
    }

    if (srcFrame->width <= 0 || srcFrame->height <= 0)
        return false;

    if (srcFrame->format == AV_PIX_FMT_NONE)
        return false;

    const int width = srcFrame->width;
    const int height = srcFrame->height;
    const AVPixelFormat srcFormat = static_cast<AVPixelFormat>(srcFrame->format);

    bool isFullRange = false;
    AVPixelFormat fixedSrcFormat = FixDeprecatedPixelFormat(srcFormat, isFullRange);

    // Update SwsContext if the source properties have changed
    SwsContext* newCtx = sws_getCachedContext(m_swsContext.get(), width, height, fixedSrcFormat, width, height, dstFormat, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (newCtx != m_swsContext.get())
    {
        m_swsContext.release();
        m_swsContext.reset(newCtx);
    }

    if (!m_swsContext)
        return false;

    const int srcRange = isFullRange ? 1 : 0;
    const int* coefficients = sws_getCoefficients(SWS_CS_DEFAULT);
    int result = sws_setColorspaceDetails(m_swsContext.get(), coefficients, srcRange, coefficients, 1, 0, 1 << 16, 1 << 16);
    if (result < 0)
    {
        return false;
    }

    // Configure destination frame
    dstFrame->format = dstFormat;
    dstFrame->width = width;
    dstFrame->height = height;

    // Allocate destination buffer
    if (av_frame_get_buffer(dstFrame, 0) < 0)
        return false;

    // Perform pixel format conversion
    const int outputHeight = sws_scale(m_swsContext.get(), srcFrame->data, srcFrame->linesize, 0, height, dstFrame->data, dstFrame->linesize);
    if (outputHeight != height)
    {
        av_frame_unref(dstFrame);
        return false;
    }

    result = av_frame_copy_props(dstFrame, srcFrame);
    if (result < 0)
    {
        av_frame_unref(dstFrame);
        return false;
    }

    return true;
}

AVPixelFormat CPlaybackEngine::FixDeprecatedPixelFormat(AVPixelFormat format, bool& isFullRange) const
{
    isFullRange = false;

    switch (format)
    {
    case AV_PIX_FMT_YUVJ420P:
        isFullRange = true;
        return AV_PIX_FMT_YUV420P;
    case AV_PIX_FMT_YUVJ422P:
        isFullRange = true;
        return AV_PIX_FMT_YUV422P;
    case AV_PIX_FMT_YUVJ444P:
        isFullRange = true;
        return AV_PIX_FMT_YUV444P;
    case AV_PIX_FMT_YUVJ440P:
        isFullRange = true;
        return AV_PIX_FMT_YUV440P;
    case AV_PIX_FMT_YUVJ411P:
        isFullRange = true;
        return AV_PIX_FMT_YUV411P;
    default:
        return format;
    }
}
