#include "UrlInputWorker.h"

#include "PluginLog.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

extern "C"
{
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/common.h>
#include <libavutil/mathematics.h>
}

namespace
{
constexpr auto ioTimeout = std::chrono::seconds(10);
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
}

UrlInputWorker::UrlInputWorker(std::string url, uzcv_codec_t codec, StartDecoder startDecoder,
    PacketSink packetSink, FlushDecoder flushDecoder)
    : url_(std::move(url)), codec_(codec), startDecoder_(std::move(startDecoder)),
      packetSink_(std::move(packetSink)), flushDecoder_(std::move(flushDecoder))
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
    return worker.cancelled_ || Clock::now().time_since_epoch().count() >= worker.ioDeadline_;
}

bool UrlInputWorker::WaitUntil(Clock::time_point deadline)
{
    std::unique_lock<std::mutex> lock(waitMutex_);
    return !wake_.wait_until(lock, deadline, [this] { return cancelled_.load(); });
}

void UrlInputWorker::Run()
{
    const auto logError = [this](const char* operation, int result) {
        if (cancelled_)
            return;
        char error[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(result, error, sizeof(error));
        LogMessage(UZCV_LOG_ERROR, "URL input %s failed: %s", operation, error);
    };

    if (cancelled_)
        return;
    DemuxResources demux;
    const char* protocol = avio_find_protocol_name(url_.c_str());
    const bool localFile = protocol && std::strcmp(protocol, "file") == 0;
    if (url_.compare(0, 7, "rtsp://") == 0)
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
    ioDeadline_ = (Clock::now() + ioTimeout).time_since_epoch().count();
    int result = avformat_open_input(&demux.format, url_.c_str(), nullptr, &demux.options);
    av_dict_free(&demux.options);
    if (result < 0)
        return logError("open", result);
    result = avformat_find_stream_info(demux.format, nullptr);
    if (result < 0 || Interrupt(this))
        return logError("probe", result < 0 ? result : AVERROR(ETIMEDOUT));

    const int videoIndex = av_find_best_stream(demux.format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (videoIndex < 0)
        return logError("video stream selection", videoIndex);
    const auto* stream = demux.format->streams[videoIndex];
    const auto* parameters = stream->codecpar;
    const auto codec = parameters->codec_id == AV_CODEC_ID_H264 ? UZCV_CODEC_H264 :
        parameters->codec_id == AV_CODEC_ID_HEVC ? UZCV_CODEC_HEVC : UZCV_CODEC_AUTO;
    if (codec == UZCV_CODEC_AUTO)
    {
        LogMessage(UZCV_LOG_ERROR, "URL input codec %s is unsupported. Expected H.264 or HEVC.",
            avcodec_get_name(parameters->codec_id));
        return;
    }
    if (codec_ != UZCV_CODEC_AUTO && codec_ != codec)
    {
        LogMessage(UZCV_LOG_ERROR, "URL input codec %s does not match the configured codec %s.",
            avcodec_get_name(parameters->codec_id), codec_ == UZCV_CODEC_H264 ? "h264" : "hevc");
        return;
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
    const auto deliver = [&] {
        const auto& packet = *demux.packet;
        if (cancelled_)
            return false;
        if (packet.size <= 0)
            return true;
        const auto pts = ToMicroseconds(packet.pts, timeBase);
        if (pace)
        {
            const auto timestamp = packet.dts == AV_NOPTS_VALUE ? pts : ToMicroseconds(packet.dts, timeBase);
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
                return packetSink_(withExtradata.data(), withExtradata.size(), pts);
            }
        }
        return packetSink_(packet.data, packet.size, pts);
    };
    const auto filterAndDeliver = [&](AVPacket* input) {
        int status = av_bsf_send_packet(demux.filter, input);
        if (status < 0)
        {
            logError("Annex B filter send", status);
            return false;
        }
        while ((status = av_bsf_receive_packet(demux.filter, demux.packet)) >= 0)
        {
            const bool accepted = deliver();
            av_packet_unref(demux.packet);
            if (!accepted)
                return false;
        }
        if (status == AVERROR(EAGAIN) || status == AVERROR_EOF)
            return true;
        logError("Annex B filter receive", status);
        return false;
    };

    while (!cancelled_)
    {
        ioDeadline_ = (Clock::now() + ioTimeout).time_since_epoch().count();
        while ((result = av_read_frame(demux.format, demux.packet)) == AVERROR(EAGAIN))
        {
            if (Interrupt(this) || !WaitUntil(Clock::now() + std::chrono::milliseconds(1)))
                return logError("read", AVERROR(ETIMEDOUT));
        }
        if (result == AVERROR_EOF)
        {
            if (!cancelled_ && (!demux.filter || filterAndDeliver(nullptr)) && !cancelled_)
                flushDecoder_();
            return;
        }
        if (result < 0)
            return logError("read", result);

        const bool accepted = demux.packet->stream_index != videoIndex ||
            (demux.filter ? filterAndDeliver(demux.packet) : deliver());
        av_packet_unref(demux.packet);
        if (!accepted)
            return logError("packet delivery", AVERROR_EXTERNAL);
    }
}
