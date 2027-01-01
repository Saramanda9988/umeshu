/* Minimal AAudio header stub for host-side testing of upstream/wine/dlls/wineaaudio.drv. */
#ifndef TEST_STUB_AAUDIO_H
#define TEST_STUB_AAUDIO_H

#include <stdint.h>
#ifdef __APPLE__
#include <pthread.h>
#include <time.h>
static inline int pthread_condattr_setclock(pthread_condattr_t *attr, clockid_t clock_id)
{
    (void)attr;
    (void)clock_id;
    return 0;
}
#endif

typedef int32_t aaudio_result_t;
typedef int32_t aaudio_format_t;
typedef int32_t aaudio_stream_state_t;
typedef int32_t aaudio_direction_t;
typedef int32_t aaudio_sharing_mode_t;
typedef int32_t aaudio_performance_mode_t;
typedef int32_t aaudio_data_callback_result_t;
typedef uint32_t aaudio_channel_mask_t;
typedef int32_t aaudio_usage_t;
typedef int32_t aaudio_content_type_t;

typedef struct AAudioStreamBuilderStruct AAudioStreamBuilder;
typedef struct AAudioStreamStruct AAudioStream;

typedef aaudio_data_callback_result_t (*AAudioStream_dataCallback)(
    AAudioStream *stream, void *userData, void *audioData, int32_t numFrames);
typedef void (*AAudioStream_errorCallback)(
    AAudioStream *stream, void *userData, aaudio_result_t error);

enum
{
    AAUDIO_OK = 0,
    AAUDIO_ERROR_BASE = -900,
    AAUDIO_ERROR_DISCONNECTED = -899,
    AAUDIO_ERROR_ILLEGAL_ARGUMENT = -898,
    AAUDIO_ERROR_INVALID_FORMAT = -892,
    AAUDIO_ERROR_INVALID_RATE = -890,
    AAUDIO_ERROR_INVALID_STATE = -895,
    AAUDIO_ERROR_OUT_OF_RANGE = -885,
};

enum
{
    AAUDIO_UNSPECIFIED = 0,
    AAUDIO_DIRECTION_OUTPUT = 0,
    AAUDIO_SHARING_MODE_SHARED = 1,
    AAUDIO_FORMAT_PCM_I16 = 1,
    AAUDIO_FORMAT_PCM_FLOAT = 2,
    AAUDIO_PERFORMANCE_MODE_NONE = 10,
    AAUDIO_PERFORMANCE_MODE_POWER_SAVING = 11,
    AAUDIO_PERFORMANCE_MODE_LOW_LATENCY = 12,
    AAUDIO_CALLBACK_RESULT_CONTINUE = 0,
    AAUDIO_CALLBACK_RESULT_STOP = 1,
    AAUDIO_USAGE_GAME = 14,
    AAUDIO_CONTENT_TYPE_MUSIC = 2,
};

enum
{
    AAUDIO_STREAM_STATE_OPEN = 2,
    AAUDIO_STREAM_STATE_STARTED = 4,
    AAUDIO_STREAM_STATE_PAUSED = 6,
    AAUDIO_STREAM_STATE_FLUSHED = 8,
    AAUDIO_STREAM_STATE_STOPPED = 10,
    AAUDIO_STREAM_STATE_DISCONNECTED = 12,
    AAUDIO_STREAM_STATE_CLOSED = 13,
};

enum
{
    AAUDIO_CHANNEL_MONO = 0x1,
    AAUDIO_CHANNEL_STEREO = 0x3,
    AAUDIO_CHANNEL_2POINT1 = 0xB,
    AAUDIO_CHANNEL_TRI = 0x7,
    AAUDIO_CHANNEL_TRI_BACK = 0x103,
    AAUDIO_CHANNEL_3POINT1 = 0xF,
    AAUDIO_CHANNEL_QUAD = 0x33,
    AAUDIO_CHANNEL_QUAD_SIDE = 0x603,
    AAUDIO_CHANNEL_SURROUND = 0x107,
    AAUDIO_CHANNEL_PENTA = 0x37,
    AAUDIO_CHANNEL_5POINT1 = 0x3F,
    AAUDIO_CHANNEL_5POINT1_SIDE = 0x60F,
    AAUDIO_CHANNEL_6POINT1 = 0x13F,
    AAUDIO_CHANNEL_7POINT1 = 0x63F,
};

aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **builder);
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *builder);
void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *builder, aaudio_direction_t direction);
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *builder, aaudio_sharing_mode_t mode);
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *builder, aaudio_usage_t usage);
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *builder, aaudio_content_type_t type);
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *builder, int32_t sampleRate);
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *builder, int32_t channelCount);
void AAudioStreamBuilder_setChannelMask(AAudioStreamBuilder *builder, aaudio_channel_mask_t mask);
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *builder, aaudio_format_t format);
void AAudioStreamBuilder_setFramesPerDataCallback(AAudioStreamBuilder *builder, int32_t frames);
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *builder, AAudioStream_dataCallback cb, void *user);
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *builder, AAudioStream_errorCallback cb, void *user);
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *builder, aaudio_performance_mode_t mode);
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *builder, AAudioStream **stream);

aaudio_result_t AAudioStream_close(AAudioStream *stream);
aaudio_result_t AAudioStream_requestStart(AAudioStream *stream);
aaudio_result_t AAudioStream_requestPause(AAudioStream *stream);
aaudio_result_t AAudioStream_requestFlush(AAudioStream *stream);
aaudio_result_t AAudioStream_requestStop(AAudioStream *stream);
aaudio_stream_state_t AAudioStream_getState(AAudioStream *stream);
aaudio_result_t AAudioStream_waitForStateChange(AAudioStream *stream, aaudio_stream_state_t input,
                                                aaudio_stream_state_t *next, int64_t timeout_ns);
int32_t AAudioStream_getFramesPerBurst(AAudioStream *stream);
int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *stream);
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *stream);
aaudio_result_t AAudioStream_setBufferSizeInFrames(AAudioStream *stream, int32_t frames);
aaudio_performance_mode_t AAudioStream_getPerformanceMode(AAudioStream *stream);
aaudio_result_t AAudioStream_getTimestamp(AAudioStream *stream, int clockid, int64_t *pos, int64_t *ns);
const char *AAudio_convertResultToText(aaudio_result_t err);

#endif
