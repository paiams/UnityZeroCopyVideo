#include "UrlInputWorker.h"

#include "PluginLog.h"
#include "StreamDecoder.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

extern "C"
{
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/common.h>
#include <libavutil/avstring.h>
#include <libavutil/mathematics.h>
}

namespace
{
constexpr auto ioTimeout = std::chrono::seconds(10);
constexpr auto videoTimeout = std::chrono::seconds(3);
constexpr auto ioTimeoutUs = std::chrono::duration_cast<std::chrono::microseconds>(ioTimeout).count();
constexpr AVRational microseconds{1, 1000000};
thread_local bool isInputThread = false;

struct DemuxResources
{
    AVFormatContext* format = nullptr;
    AVBSFContext* filter = nullptr;
    AVPacket* packet = nullptr;
    AVDictionary* options = nullptr;

    ~DemuxResources()
    {
        av_dict_free(&options);
        av_packet_free(&packet);
        av_bsf_free(&filter);
        avformat_close_input(&format);
    }
};

bool IsAnnexB(const uint8_t* data, int size)
{
    return size >= 3 && data[0] == 0 && data[1] == 0 &&
        (data[2] == 1 || (size >= 4 && data[2] == 0 && data[3] == 1));
}

int64_t ToMicroseconds(int64_t timestamp, AVRational timeBase)
{
    return timestamp == AV_NOPTS_VALUE ? UZCV_PTS_UNKNOWN : av_rescale_q(timestamp, timeBase, microseconds);
}

// A stalled TCP connection can keep delivering old pictures often enough to
// defeat an inactivity timeout. Compare progress, never the two clocks' epochs.
struct LiveVideoClock
{
    using Clock = std::chrono::steady_clock;
    int64_t lastUs = UZCV_PTS_UNKNOWN;
    int64_t behindUs = 0;
    Clock::time_point arrival{}, delayedSince{};

    bool FallingBehind(int64_t timestamp)
    {
        if (timestamp == UZCV_PTS_UNKNOWN) return false;
        const auto now = Clock::now();
        if (lastUs != UZCV_PTS_UNKNOWN)
        {
            const auto advance = av_sat_sub64(timestamp, lastUs);
            if (advance <= 0 && advance >= -1000000) return false; // repeated or reordered PTS
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - arrival).count();
            // Allow 0.1% clock drift and rebase on a backwards timestamp discontinuity.
            behindUs = advance < 0 ? 0 : (std::max<int64_t>)(0, behindUs + elapsed - elapsed / 1000 - advance);
        }
        lastUs = timestamp;
        arrival = now;
        if (behindUs < 1500000) delayedSince = {};
        else if (delayedSince == Clock::time_point{}) delayedSince = now;
        else if (now - delayedSince >= std::chrono::milliseconds(500)) return true;
        return false;
    }
};
}

UrlInputWorker::UrlInputWorker(std::string url, uzcv_codec_t codec, StreamDecoder& decoder,
    StartDecoder startDecoder, StopDecoder stopDecoder)
    : url_(std::move(url)), codec_(codec), decoder_(decoder), startDecoder_(std::move(startDecoder)),
      stopDecoder_(std::move(stopDecoder))
{
}

UrlInputWorker::~UrlInputWorker()
{
    Stop();
}

bool UrlInputWorker::Start()
{
    try
    {
        worker_ = std::thread([this] {
            isInputThread = true;
            try
            {
                Run();
            }
            catch (...)
            {
                if (!cancelled_)
                    LogMessage(UZCV_LOG_ERROR, "URL input worker failed.");
            }
        });
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void UrlInputWorker::RequestCancel()
{
    {
        std::lock_guard<std::mutex> lock(waitMutex_);
        cancelled_ = true;
    }
    wake_.notify_all();
}

void UrlInputWorker::Stop()
{
    RequestCancel();
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id())
        worker_.join();
}

bool UrlInputWorker::IsInputThread()
{
    return isInputThread;
}

int UrlInputWorker::Interrupt(void* opaque)
{
    const auto& worker = *static_cast<UrlInputWorker*>(opaque);
    if (worker.cancelled_) return 1;
    // The decoder can publish its first frame after av_read_frame has already blocked.
    if (worker.monitorVideo_)
    {
        const auto last = worker.decoder_.GetFrameQueue().LastReady();
        if (last != Clock::time_point{}) return Clock::now() - last >= videoTimeout;
    }
    return Clock::now().time_since_epoch().count() >= worker.ioDeadline_;
}

bool UrlInputWorker::WaitUntil(Clock::time_point deadline)
{
    std::unique_lock<std::mutex> lock(waitMutex_);
    return !wake_.wait_until(lock, deadline, [this] { return cancelled_.load(); });
}

void UrlInputWorker::Run()
{
    // Finite files and HTTP downloads must drain at EOF, including delayed B frames.
    bool live = false;
    for (const char* prefix : {"rtsp://", "rtmp://", "rtp://", "udp://", "srt://"})
        live |= av_stristart(url_.c_str(), prefix, nullptr) != 0;
    auto delay = std::chrono::milliseconds(250);
    while (!cancelled_)
    {
        const bool retry = RunSession(live);
        if (!live || cancelled_) return;
        monitorVideo_ = false;
        const bool hadVideo = decoder_.GetFrameQueue().LastReady() != Clock::time_point{};
        stopDecoder_();
        if (!retry) return;
        if (hadVideo) delay = std::chrono::milliseconds(250);
        if (!WaitUntil(Clock::now() + delay)) return;
        delay = (std::min)(delay * 2, std::chrono::milliseconds(2000));
    }
}

// True requests a fresh demuxer and decoder. Never retry a configured codec mismatch.
bool UrlInputWorker::RunSession(bool live)
{
    const auto logError = [this, live](const char* operation, int result, bool transient = false) {
        if (cancelled_)
            return false;
        const bool retry = live && transient && result != AVERROR_PROTOCOL_NOT_FOUND &&
            result != AVERROR_HTTP_UNAUTHORIZED && result != AVERROR_HTTP_FORBIDDEN &&
            result != AVERROR_HTTP_BAD_REQUEST && result != AVERROR(ENOMEM);
        if (retry && warned_ && decoder_.GetFrameQueue().LastReady() == Clock::time_point{}) return true;
        warned_ = retry;
        char error[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(result, error, sizeof(error));
        const char* reason = result == AVERROR(ETIMEDOUT) || result == AVERROR_EXIT ? "timed out" : error;
        LogMessage(retry ? UZCV_LOG_WARNING : UZCV_LOG_ERROR, "URL input %s failed: %s%s",
            operation, reason, retry ? ". Reconnecting." : "");
        return retry;
    };

    if (cancelled_)
        return false;
    DemuxResources demux;
    const char* protocol = avio_find_protocol_name(url_.c_str());
    const bool localFile = protocol && std::strcmp(protocol, "file") == 0;
    if (av_stristart(url_.c_str(), "rtsp://", nullptr))
    {
        av_dict_set(&demux.options, "rtsp_transport", "tcp", 0);
        av_dict_set_int(&demux.options, "timeout", ioTimeoutUs, 0);
    }
    else if (!localFile)
    {
        av_dict_set_int(&demux.options, "rw_timeout", ioTimeoutUs, 0);
        if (url_.compare(0, 6, "udp://") == 0 || url_.compare(0, 6, "srt://") == 0)
            av_dict_set_int(&demux.options, "timeout", ioTimeoutUs, 0);
    }

    demux.format = avformat_alloc_context();
    if (!demux.format)
        return logError("context allocation", AVERROR(ENOMEM));
    demux.format->interrupt_callback = {Interrupt, this};
    // A probe for an unneeded PID (e.g. AAC on MPEG-TS) can hold the entire packet queue.
    if (live) demux.format->max_probe_packets = 8;
    ioDeadline_ = (Clock::now() + ioTimeout).time_since_epoch().count();
    int result = avformat_open_input(&demux.format, url_.c_str(), nullptr, &demux.options);
    av_dict_free(&demux.options);
    if (result < 0)
        return logError("open", result, true);
    // We need codec parameters, not a multi-second frame-rate estimate on a live feed.
    if (live) demux.format->max_analyze_duration = 500000;
    result = avformat_find_stream_info(demux.format, nullptr);
    if (result < 0 || Interrupt(this))
        return logError("probe", result < 0 ? result : AVERROR(ETIMEDOUT), true);

    const int videoIndex = av_find_best_stream(demux.format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (videoIndex < 0)
        return logError("video stream selection", videoIndex, true);
    const auto* stream = demux.format->streams[videoIndex];
    const auto* parameters = stream->codecpar;
    const auto codec = parameters->codec_id == AV_CODEC_ID_H264 ? UZCV_CODEC_H264 :
        parameters->codec_id == AV_CODEC_ID_HEVC ? UZCV_CODEC_HEVC : UZCV_CODEC_AUTO;
    if (codec == UZCV_CODEC_AUTO)
    {
        LogMessage(UZCV_LOG_ERROR, "URL input codec %s is unsupported. Expected H.264 or HEVC.",
            avcodec_get_name(parameters->codec_id));
        return false;
    }
    if (codec_ != UZCV_CODEC_AUTO && codec_ != codec)
    {
        LogMessage(UZCV_LOG_ERROR, "URL input codec %s does not match the configured codec %s.",
            avcodec_get_name(parameters->codec_id), codec_ == UZCV_CODEC_H264 ? "h264" : "hevc");
        return false;
    }

    const bool hasExtradata = parameters->extradata && parameters->extradata_size > 0;
    bool prependExtradata = hasExtradata && IsAnnexB(parameters->extradata, parameters->extradata_size);
    if (hasExtradata && !prependExtradata)
    {
        const auto* filter = av_bsf_get_by_name(codec == UZCV_CODEC_H264 ? "h264_mp4toannexb" : "hevc_mp4toannexb");
        if (!filter)
            return logError("Annex B filter lookup", AVERROR_BSF_NOT_FOUND);
        result = av_bsf_alloc(filter, &demux.filter);
        if (result >= 0)
        {
            demux.filter->time_base_in = stream->time_base;
            result = avcodec_parameters_copy(demux.filter->par_in, parameters);
        }
        if (result >= 0)
            result = av_bsf_init(demux.filter);
        if (result < 0)
            return logError("Annex B filter initialization", result);
    }

    demux.packet = av_packet_alloc();
    if (!demux.packet)
        return logError("packet allocation", AVERROR(ENOMEM));
    if (cancelled_ || !startDecoder_(codec))
        return logError("decoder start", AVERROR_EXTERNAL);

    const auto timeBase = demux.filter ? demux.filter->time_base_out : stream->time_base;
    const bool pace = localFile && demux.format->pb &&
        (demux.format->pb->seekable & AVIO_SEEKABLE_NORMAL);
    int64_t firstTimestamp = UZCV_PTS_UNKNOWN;
    Clock::time_point playbackStart;
    LiveVideoClock timeline;
    bool fallingBehind = false;
    const auto deliver = [&] {
        const auto& packet = *demux.packet;
        if (cancelled_)
            return false;
        if (packet.size <= 0)
            return true;
        const auto pts = ToMicroseconds(packet.pts, timeBase);
        const auto timestamp = packet.dts == AV_NOPTS_VALUE ? pts : ToMicroseconds(packet.dts, timeBase);
        if (live && timeline.FallingBehind(timestamp))
        {
            fallingBehind = true;
            return false;
        }
        if (pace)
        {
            if (timestamp != UZCV_PTS_UNKNOWN)
            {
                if (firstTimestamp == UZCV_PTS_UNKNOWN)
                {
                    firstTimestamp = timestamp;
                    playbackStart = Clock::now();
                }
                const auto delay = av_sat_sub64(timestamp, firstTimestamp);
                const auto maxDelay = std::chrono::duration_cast<std::chrono::microseconds>(
                    Clock::time_point::max() - playbackStart).count();
                if (delay > 0 && !WaitUntil(playbackStart + std::chrono::microseconds((std::min)(delay, maxDelay))))
                    return false;
            }
        }

        if (prependExtradata)
        {
            prependExtradata = false;
            const auto extraSize = parameters->extradata_size;
            if (packet.size < extraSize || std::memcmp(packet.data, parameters->extradata, extraSize) != 0)
            {
                std::vector<uint8_t> withExtradata(parameters->extradata, parameters->extradata + extraSize);
                withExtradata.insert(withExtradata.end(), packet.data, packet.data + packet.size);
                return decoder_.EnqueuePacket(withExtradata.data(), withExtradata.size(), pts, live);
            }
        }
        return decoder_.EnqueuePacket(packet.data, packet.size, pts, live);
    };
    const auto filterAndDeliver = [&](AVPacket* input) {
        int status = av_bsf_send_packet(demux.filter, input);
        if (status < 0) return status;
        while ((status = av_bsf_receive_packet(demux.filter, demux.packet)) >= 0)
        {
            const bool accepted = deliver();
            av_packet_unref(demux.packet);
            if (!accepted)
                return AVERROR_EXTERNAL;
        }
        return status == AVERROR(EAGAIN) || status == AVERROR_EOF ? 0 : status;
    };

    ioDeadline_ = (Clock::now() + ioTimeout).time_since_epoch().count();
    monitorVideo_ = live;
    while (!cancelled_)
    {
        if (!live) ioDeadline_ = (Clock::now() + ioTimeout).time_since_epoch().count();
        if (Interrupt(this))
            return logError("video", AVERROR(ETIMEDOUT), true);
        while ((result = av_read_frame(demux.format, demux.packet)) == AVERROR(EAGAIN))
        {
            if (Interrupt(this) || !WaitUntil(Clock::now() + std::chrono::milliseconds(1)))
                return logError("read", AVERROR(ETIMEDOUT), true);
        }
        if (result == AVERROR_EOF && !live)
        {
            if (!cancelled_ && demux.filter && (result = filterAndDeliver(nullptr)) < 0)
                return logError("Annex B filter drain", result);
            if (!cancelled_ && !decoder_.Flush())
                return logError("decoder drain", AVERROR(ETIMEDOUT));
            return false;
        }
        if (result < 0)
            return logError("read", result, true);

        if (demux.packet->stream_index == videoIndex)
        {
            if (live && (demux.packet->flags & AV_PKT_FLAG_CORRUPT))
            {
                if (demux.filter) av_bsf_flush(demux.filter);
                decoder_.DropCorruptPacket();
            }
            else
                result = demux.filter ? filterAndDeliver(demux.packet) : (deliver() ? 0 : AVERROR_EXTERNAL);
        }
        av_packet_unref(demux.packet);
        if (fallingBehind)
            return logError("video timeline", AVERROR(ETIMEDOUT), true);
        if (result < 0)
            return logError("packet delivery", result, result == AVERROR_INVALIDDATA || result == AVERROR(EIO));
    }
    return false;
}
