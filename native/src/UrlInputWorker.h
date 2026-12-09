#pragma once

#include "uzcv_api.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

class UrlInputWorker
{
public:
    using StartDecoder = std::function<bool(uzcv_codec_t)>;
    using PacketSink = std::function<bool(const uint8_t*, size_t, int64_t)>;
    using FlushDecoder = std::function<void()>;

    UrlInputWorker(std::string url, uzcv_codec_t codec, StartDecoder startDecoder,
        PacketSink packetSink, FlushDecoder flushDecoder);
    ~UrlInputWorker();

    bool Start();
    void RequestCancel();
    void Stop();
    static bool IsInputThread();

private:
    using Clock = std::chrono::steady_clock;

    static int Interrupt(void* opaque);
    bool WaitUntil(Clock::time_point deadline);
    void Run();

    const std::string url_;
    const uzcv_codec_t codec_;
    const StartDecoder startDecoder_;
    const PacketSink packetSink_;
    const FlushDecoder flushDecoder_;
    std::atomic<bool> cancelled_{false};
    std::atomic<Clock::duration::rep> ioDeadline_{0};
    std::mutex waitMutex_;
    std::condition_variable wake_;
    std::thread worker_;
};
