#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
  #if defined(UZCV_EXPORTS)
    #define UZCV_API __declspec(dllexport)
  #else
    #define UZCV_API __declspec(dllimport)
  #endif
  #define UZCV_CALL __stdcall
#else
  #define UZCV_API __attribute__((visibility("default")))
  #define UZCV_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ABI version for runtime compatibility checks between C# and native plugin.
#define UZCV_ABI_VERSION 1
#define UZCV_PTS_UNKNOWN ((int64_t)INT64_MIN)
#define UZCV_RENDER_EVENT_UPDATE 1

// Status-returning functions return 0 on success and a negative code on error.
typedef enum uzcv_result_t {
    UZCV_OK = 0,
    UZCV_E_INVALID_ARGUMENT = -1,
    UZCV_E_INVALID_STREAM = -2,
    UZCV_E_UNSUPPORTED = -3,
    UZCV_E_FAILED = -4,
} uzcv_result_t;

typedef int32_t uzcv_stream_t;
#define UZCV_INVALID_STREAM ((uzcv_stream_t)-1)

typedef enum uzcv_codec_t {
    UZCV_CODEC_AUTO = 0,
    UZCV_CODEC_H264 = 1,
    UZCV_CODEC_HEVC = 2,
} uzcv_codec_t;

typedef enum uzcv_backend_t {
    UZCV_BACKEND_AUTO     = 0,
    UZCV_BACKEND_CUDA     = 1,
    UZCV_BACKEND_D3D12VA  = 2,
    UZCV_BACKEND_D3D11VA  = 3,
    UZCV_BACKEND_VULKAN   = 4,
    UZCV_BACKEND_METAL    = 5,
    UZCV_BACKEND_SOFTWARE = 6,
} uzcv_backend_t;

typedef enum uzcv_output_format_t {
    UZCV_FORMAT_RGBA = 0,
    UZCV_FORMAT_NV12 = 1,
} uzcv_output_format_t;

typedef enum uzcv_log_level_t {
    UZCV_LOG_DEBUG   = 0,
    UZCV_LOG_INFO    = 1,
    UZCV_LOG_WARNING = 2,
    UZCV_LOG_ERROR   = 3,
} uzcv_log_level_t;

typedef struct uzcv_stream_config_t {
    uint32_t struct_size;        // sizeof(uzcv_stream_config_t)
    int32_t  codec;              // uzcv_codec_t
    int32_t  preferred_backend;  // uzcv_backend_t
    int32_t  output_format;      // uzcv_output_format_t (default: NV12)
    int32_t  enable_zero_copy;   // 1 = enabled, 0 = disabled
    int32_t  max_queued_frames;  // 0 = default bounded queue (e.g. 3)
} uzcv_stream_config_t;

// Counters are per decoder session. A source change or reconnect can return a zero snapshot.
typedef struct uzcv_stream_stats_t {
    uint64_t packets_received;
    uint64_t frames_decoded;
    uint64_t frames_rendered;   // Texture submissions, not display refreshes.
    uint64_t frames_dropped;    // Decoded pictures discarded before submission.
    uint64_t packets_dropped;   // Compressed input discarded before decode.
    int32_t  width;
    int32_t  height;
    int32_t  active_backend;     // uzcv_backend_t
    int32_t  zero_copy_active;   // 1 = active, 0 = CPU-staged
    int32_t  color_space;        // 0=BT.709, 1=BT.601, 2=BT.2020
    int32_t  full_range;         // 0=Limited, 1=Full
    int32_t  queued_frames;     // Ready output only. Excludes compressed input and in-flight GPU work.
} uzcv_stream_stats_t;

typedef void (UZCV_CALL *uzcv_log_callback_t)(int32_t level, const char* message);

// Global lifecycle & diagnostics
UZCV_API uint32_t UZCV_CALL uzcv_get_abi_version(void);
UZCV_API void     UZCV_CALL uzcv_set_log_callback(uzcv_log_callback_t callback);

// Returns a monotonically increasing positive handle, or UZCV_INVALID_STREAM on failure.
// UZCV_CODEC_AUTO defers decoder startup until uzcv_open_url probes H.264 or HEVC.
UZCV_API uzcv_stream_t UZCV_CALL uzcv_create_stream(const uzcv_stream_config_t* config);
// Destroy is idempotent.
UZCV_API void          UZCV_CALL uzcv_destroy_stream(uzcv_stream_t stream);

// Input sources
// Push raw Annex-B H.264 or HEVC. Returns UZCV_E_UNSUPPORTED for UZCV_CODEC_AUTO
// streams or while a URL session is active.
// pts_us is in signed microseconds or UZCV_PTS_UNKNOWN. flags is reserved and must be 0.
UZCV_API int32_t UZCV_CALL uzcv_push_packet(
    uzcv_stream_t  stream,
    const uint8_t* data,
    size_t         size,
    int64_t        pts_us,
    uint32_t       flags);

// Validates the stream and non-empty UTF-8 URL or path, replaces the current URL session,
// and returns UZCV_OK once the asynchronous open is accepted. Probe failures are logged.
// Live RTSP/RTMP/RTP/UDP inputs retry transient failures. Finite local/HTTP inputs drain at EOF.
// The URL stays selected until closed or replaced, including during retry and after EOF.
UZCV_API int32_t UZCV_CALL uzcv_open_url(uzcv_stream_t stream, const char* url);
// Stops the current URL session. Safe to call repeatedly or with an invalid handle.
UZCV_API void    UZCV_CALL uzcv_close_url(uzcv_stream_t stream);

// Unity texture binding
UZCV_API int32_t UZCV_CALL uzcv_set_rgba_texture(
    uzcv_stream_t stream,
    void*         rgba_texture,
    int32_t       width,
    int32_t       height);

UZCV_API int32_t UZCV_CALL uzcv_set_nv12_textures(
    uzcv_stream_t stream,
    void*         y_texture,
    void*         uv_texture,
    int32_t       width,
    int32_t       height);

// Telemetry & render event
UZCV_API int32_t UZCV_CALL uzcv_get_stats(uzcv_stream_t stream, uzcv_stream_stats_t* out_stats);
// Elapsed microseconds from raw/live packet enqueue to now for the last submitted picture.
// Returns -1 for finite sources, missing timestamps, no submission or an invalid handle.
UZCV_API int64_t UZCV_CALL uzcv_get_live_frame_age_us(uzcv_stream_t stream);
// Reject expired raw/live pictures before upload. Zero disables this opt-in limit.
// The caller must also hide a previously submitted picture when its age exceeds the limit.
UZCV_API int32_t UZCV_CALL uzcv_set_live_frame_age_limit_ms(uzcv_stream_t stream, int32_t limit_ms);
UZCV_API void*   UZCV_CALL uzcv_get_render_event_func(void);

#ifdef __cplusplus
}
#endif
