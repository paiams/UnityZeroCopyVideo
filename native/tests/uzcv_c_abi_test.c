#include "uzcv_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "line %d: %s failed\n", __LINE__, #expression); \
        return EXIT_FAILURE; \
    } \
} while (0)

static void UZCV_CALL log_callback(int32_t level, const char* message)
{
    (void)level;
    (void)message;
}

static int check_ffmpeg(const char* dll, const char* prefix, const char* expected_config)
{
    HMODULE module = GetModuleHandleA(dll);
    CHECK(module);
    typedef const char* (*text_fn)(void);
    typedef unsigned (*version_fn)(void);
    char symbol[64];
    snprintf(symbol, sizeof symbol, "%s_license", prefix);
    text_fn license = (text_fn)GetProcAddress(module, symbol);
    snprintf(symbol, sizeof symbol, "%s_configuration", prefix);
    text_fn configuration = (text_fn)GetProcAddress(module, symbol);
    snprintf(symbol, sizeof symbol, "%s_version", prefix);
    version_fn version = (version_fn)GetProcAddress(module, symbol);
    CHECK(license && configuration && version);
    const unsigned v = version();
    printf("%s %u.%u.%u | %s\n", dll, v >> 16, (v >> 8) & 255, v & 255, license());
    CHECK(strcmp(license(), "LGPL version 3 or later") == 0);
    CHECK(strcmp(configuration(), expected_config) == 0);
    return EXIT_SUCCESS;
}

int main(int argc, char** argv)
{
    CHECK(argc == 1 || argc == 2);
    if (argc == 2)
    {
        CHECK(check_ffmpeg("avcodec-62.dll", "avcodec", argv[1]) == EXIT_SUCCESS);
        CHECK(check_ffmpeg("avformat-62.dll", "avformat", argv[1]) == EXIT_SUCCESS);
        CHECK(check_ffmpeg("avutil-60.dll", "avutil", argv[1]) == EXIT_SUCCESS);
        CHECK(check_ffmpeg("swscale-9.dll", "swscale", argv[1]) == EXIT_SUCCESS);
    }
    const uzcv_stream_config_t config = {
        sizeof(uzcv_stream_config_t), UZCV_CODEC_H264, UZCV_BACKEND_SOFTWARE,
        UZCV_FORMAT_NV12, 0, 0
    };
    const uint8_t data[] = {0};
    const char url[] = "uzcv-nonexistent-directory/fixture.mp4";
    uint8_t texture_placeholder = 0;
    uzcv_stream_stats_t stats = {0};

    CHECK(uzcv_get_abi_version() == UZCV_ABI_VERSION);
    CHECK(uzcv_get_live_frame_age_us(UZCV_INVALID_STREAM) == -1);
    CHECK(uzcv_set_live_frame_age_limit_ms(UZCV_INVALID_STREAM, 100) == UZCV_E_INVALID_STREAM);
    uzcv_set_log_callback(log_callback);
    CHECK(uzcv_create_stream(NULL) == UZCV_INVALID_STREAM);

    uzcv_stream_config_t invalid = config;
    invalid.struct_size--;
    CHECK(uzcv_create_stream(&invalid) == UZCV_INVALID_STREAM);
    invalid = config;
    invalid.codec = -1;
    CHECK(uzcv_create_stream(&invalid) == UZCV_INVALID_STREAM);
    invalid.codec = UZCV_CODEC_HEVC + 1;
    CHECK(uzcv_create_stream(&invalid) == UZCV_INVALID_STREAM);
    invalid = config;
    invalid.preferred_backend = -1;
    CHECK(uzcv_create_stream(&invalid) == UZCV_INVALID_STREAM);
    invalid.preferred_backend = UZCV_BACKEND_SOFTWARE + 1;
    CHECK(uzcv_create_stream(&invalid) == UZCV_INVALID_STREAM);
    invalid = config;
    invalid.max_queued_frames = -1;
    CHECK(uzcv_create_stream(&invalid) == UZCV_INVALID_STREAM);

    const uzcv_stream_t nv12 = uzcv_create_stream(&config);
    CHECK(uzcv_get_live_frame_age_us(nv12) == -1);
    CHECK(uzcv_set_live_frame_age_limit_ms(nv12, -1) == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_set_live_frame_age_limit_ms(nv12, 100) == UZCV_OK);
    CHECK(uzcv_set_live_frame_age_limit_ms(nv12, 0) == UZCV_OK);
    uzcv_stream_config_t rgba_config = config;
    rgba_config.output_format = UZCV_FORMAT_RGBA;
    const uzcv_stream_t rgba = uzcv_create_stream(&rgba_config);
    CHECK(nv12 > 0);
    CHECK(rgba > nv12);

    uzcv_stream_config_t auto_config = config;
    auto_config.codec = UZCV_CODEC_AUTO;
    const uzcv_stream_t auto_stream = uzcv_create_stream(&auto_config);
    CHECK(auto_stream > 0);
    CHECK(uzcv_get_stats(auto_stream, &stats) == UZCV_OK);
    CHECK(stats.frames_decoded == 0);
    CHECK(uzcv_push_packet(auto_stream, data, sizeof(data), 0, 0) == UZCV_E_UNSUPPORTED);
    uzcv_close_url(auto_stream);
    uzcv_close_url(auto_stream);
    uzcv_destroy_stream(auto_stream);
    uzcv_destroy_stream(auto_stream);
    CHECK(uzcv_get_stats(auto_stream, &stats) == UZCV_E_INVALID_STREAM);

    CHECK(uzcv_push_packet(UZCV_INVALID_STREAM, data, sizeof(data), 0, 0) == UZCV_E_INVALID_STREAM);
    CHECK(uzcv_push_packet(nv12, NULL, sizeof(data), 0, 0) == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_push_packet(nv12, data, 0, 0, 0) == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_push_packet(nv12, data, sizeof(data), 0, 1) == UZCV_E_INVALID_ARGUMENT);

    CHECK(uzcv_open_url(nv12, NULL) == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_open_url(nv12, "") == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_open_url(UZCV_INVALID_STREAM, url) == UZCV_E_INVALID_STREAM);
    CHECK(uzcv_open_url(nv12, url) == UZCV_OK);
    uzcv_close_url(nv12);
    uzcv_close_url(nv12);
    uzcv_close_url(UZCV_INVALID_STREAM);
    CHECK(uzcv_get_stats(nv12, &stats) == UZCV_OK);

    CHECK(uzcv_set_rgba_texture(rgba, NULL, 64, 64) == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_set_rgba_texture(rgba, &texture_placeholder, 64, 0) == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_set_nv12_textures(nv12, &texture_placeholder, NULL, 64, 64) == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_set_nv12_textures(nv12, &texture_placeholder, &texture_placeholder, -1, 64)
          == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_set_rgba_texture(nv12, &texture_placeholder, 64, 64) == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_set_nv12_textures(rgba, &texture_placeholder, &texture_placeholder, 64, 64)
          == UZCV_E_INVALID_ARGUMENT);
    CHECK(uzcv_set_rgba_texture(rgba, NULL, 0, 0) == UZCV_OK);
    CHECK(uzcv_set_nv12_textures(nv12, NULL, NULL, 0, 0) == UZCV_OK);

    uzcv_destroy_stream(nv12);
    uzcv_destroy_stream(nv12);
    uzcv_close_url(nv12);
    CHECK(uzcv_get_stats(nv12, &stats) == UZCV_E_INVALID_STREAM);
    CHECK(uzcv_get_live_frame_age_us(nv12) == -1);
    CHECK(uzcv_push_packet(nv12, data, sizeof(data), 0, 0) == UZCV_E_INVALID_STREAM);
    CHECK(uzcv_open_url(nv12, url) == UZCV_E_INVALID_STREAM);
    CHECK(uzcv_set_nv12_textures(nv12, NULL, NULL, 0, 0) == UZCV_E_INVALID_STREAM);
    CHECK(uzcv_get_stats(rgba, &stats) == UZCV_OK);
    uzcv_destroy_stream(rgba);
    CHECK(uzcv_set_rgba_texture(rgba, NULL, 0, 0) == UZCV_E_INVALID_STREAM);

    uzcv_set_log_callback(NULL);
    puts("C11 ABI validation passed");
    return EXIT_SUCCESS;
}
