#pragma once

#include "uzcv_api.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

class StreamDecoder;

class UrlInputWorker
{
public:
    using StartDecoder = std::function<bool(uzcv_codec_t)>;
    using StopDecoder = std::function<void()>;

    UrlInputWorker(std::string url, uzcv_codec_t codec, StreamDecoder& decoder,
        StartDecoder startDecoder, StopDecoder stopDecoder);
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
    bool RunSession(bool live);

    const std::string url_;
    const uzcv_codec_t codec_;
    StreamDecoder& decoder_;
    const StartDecoder startDecoder_;
    const StopDecoder stopDecoder_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> monitorVideo_{false};
    bool warned_ = false;
    std::atomic<Clock::duration::rep> ioDeadline_{0};
    std::mutex waitMutex_;
    std::condition_variable wake_;
    std::thread worker_;
};
