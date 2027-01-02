#define _POSIX_C_SOURCE 200809L
#include "local_test_esplus.h"
#include "mlengine.h"

#include "wmp_esplus_abi.h"
#include "wmp_esplus_adapter.h"
#include "local_test_feeder.h"
#include "dolby_pcm_decoder.h"
#include "opus_eac3_transcoder.h"
#include "engine_pulseaudio.h"
#include "../../../moonlight-common-c/src/Limelight.h"
#include "../../../moonlight-common-c/src/FfmpegOpusMapping.h"

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>


#define LOCAL_ESPLUS_IDLE 0
#define LOCAL_ESPLUS_STARTING 1
#define LOCAL_ESPLUS_RUNNING 2
#define LOCAL_ESPLUS_STOPPING 3
#define LOCAL_ESPLUS_FINISHED 4
#define LOCAL_ESPLUS_FAILED 5

#define LOCAL_ESPLUS_SETUP_TIMEOUT_MS 10000
#define LOCAL_ESPLUS_BACKPRESSURE_TIMEOUT_MS 1000

typedef struct {
    int width;
    int height;
    int fps;
} local_video_description;

typedef struct {
    int x, y, width, height;
    int viewport_width, viewport_height;
    int rc;
} local_window_request;

/*
 * Samsung TV video display rectangles use a fixed 1920x1080 coordinate
 * space, independently of the WebApp viewport and the physical panel mode.
 * The Wayland screen size is used to create the fullscreen shell window only;
 * it must not scale the ESPlus video-plane destination rectangle.
 */
#define LOCAL_ESPLUS_DISPLAY_WIDTH 1920
#define LOCAL_ESPLUS_DISPLAY_HEIGHT 1080
#define LOCAL_ESPLUS_DISPLAY_MODE_DST_ROI 5

static int map_video_rect_to_display(const local_window_request *request,
                                     int *x, int *y, int *width, int *height)
{
    int64_t mapped_x, mapped_y, mapped_width, mapped_height;

    if (!request || !x || !y || !width || !height ||
        request->viewport_width <= 0 || request->viewport_height <= 0 ||
        request->x < 0 || request->y < 0 ||
        request->width <= 0 || request->height <= 0 ||
        (int64_t)request->x + request->width > request->viewport_width ||
        (int64_t)request->y + request->height > request->viewport_height)
        return -1;

    mapped_x = ((int64_t)request->x * LOCAL_ESPLUS_DISPLAY_WIDTH +
                request->viewport_width / 2) / request->viewport_width;
    mapped_y = ((int64_t)request->y * LOCAL_ESPLUS_DISPLAY_HEIGHT +
                request->viewport_height / 2) / request->viewport_height;
    mapped_width = ((int64_t)request->width * LOCAL_ESPLUS_DISPLAY_WIDTH +
                    request->viewport_width / 2) / request->viewport_width;
    mapped_height = ((int64_t)request->height * LOCAL_ESPLUS_DISPLAY_HEIGHT +
                     request->viewport_height / 2) / request->viewport_height;

    if (mapped_x < 0 || mapped_y < 0 ||
        mapped_width <= 0 || mapped_height <= 0 ||
        mapped_x + mapped_width > LOCAL_ESPLUS_DISPLAY_WIDTH ||
        mapped_y + mapped_height > LOCAL_ESPLUS_DISPLAY_HEIGHT)
        return -1;

    *x = (int)mapped_x;
    *y = (int)mapped_y;
    *width = (int)mapped_width;
    *height = (int)mapped_height;
    return 0;
}

typedef struct {
    void *ecore_lib;
    void *ecore_wl2_lib;
    void *elementary_lib;
    int (*elm_init)(int, char **);
    int (*elm_shutdown)(void);
    void *(*elm_win_add)(void *, const char *, int);
    void (*elm_win_prop_focus_skip_set)(void *, unsigned char);
    void (*elm_win_alpha_set)(void *, unsigned char);
    void (*elm_win_raise)(void *);
    void (*elm_win_screen_size_get)(const void *, int *, int *, int *, int *);
    void (*evas_object_resize)(void *, int, int);
    void (*evas_object_show)(void *);
    void (*evas_object_del)(void *);
    int elementary_initialized;
    int elementary_active;
    int (*ecore_init)(void);
    int (*ecore_shutdown)(void);
    int (*ecore_wl2_init)(void);
    int (*ecore_wl2_shutdown)(void);
    void *(*display_connect)(const char *);
    void (*display_disconnect)(void *);
    void *(*window_new)(void *, void *, int, int, int, int);
    void (*window_show)(void *);
    void (*window_lower)(void *);
    void (*window_raise)(void *);
    void (*window_activate)(void *);
    void (*window_alpha_set)(void *, unsigned char);
    void (*window_free)(void *);
    void (*display_flush)(void *);
    void (*display_sync)(void *);
    void *(*main_loop_thread_safe_call_sync)(void *(*)(void *), void *);
    void *display;
    void *window;
    int ecore_initialized;
    int wl2_initialized;
} local_ecore_context;

typedef struct {
    pthread_mutex_t control_mutex;
    pthread_mutex_t feeder_mutex;
    pthread_mutex_t state_mutex;
    pthread_cond_t state_changed;
    pthread_t worker;
    int worker_started;
    atomic_int state;
    atomic_int stop_requested;
    atomic_int worker_finished;
    atomic_int error_code;
    atomic_uint generation;
    atomic_uint callbacks_inflight;
    int ready_audio;
    int ready_video;
    int prepare_done;
    int prepare_success;
    int started;
    int bound;
    int feeder_initialized;
    int video_submitted;
    char error[192];

    wmp_esplus_api_t api;
    wmp_esplus_adapter_t adapter;
    void *player;
    local_ecore_context ecore;
    ml_local_test_feeder feeder;

    uint8_t *video_data;
    size_t video_size;
    uint8_t *audio_data;
    size_t audio_size;
    uint8_t *converted_audio_data;
    size_t converted_audio_size;
    ml_local_test_packet *converted_audio_packets;
    size_t converted_audio_count;
    ml_local_test_packet *video_packets;
    size_t video_count;
    ml_local_test_packet *audio_packets;
    size_t audio_count;
    int64_t timestamp_origin_us;
    int audio_codec;
    int audio_channels;
    int requested_output_channels;
    int upmix_enabled;
    int pulse_audio_active;
    ml_audio_route_result audio_route;
    uint16_t opus_pre_skip_samples;
    int audio_sample_rate;
    int legacy_mode_enabled;
    int game_mode_enabled;
    int audio_sync_enabled;
    int video_sync_enabled;
    int video_window_priority_enabled;
    int disable_preroll;
    int prepared;
    const ml_local_test_packet *pending_audio[32];
    size_t pending_audio_count;
    uint8_t *audio_codec_data;
    size_t audio_codec_data_size;
    local_video_description video;
    int video_x, video_y, video_width, video_height;
    int viewport_width, viewport_height;
} local_esplus_test;

static int prepare_audio_route(local_esplus_test *test);
static const ml_local_test_packet *audio_packets_for_feeder(
    local_esplus_test *test, size_t *count);

static local_esplus_test g_test = {
    .control_mutex = PTHREAD_MUTEX_INITIALIZER,
    .feeder_mutex = PTHREAD_MUTEX_INITIALIZER,
    .state_mutex = PTHREAD_MUTEX_INITIALIZER,
    .state_changed = PTHREAD_COND_INITIALIZER,
    .state = ATOMIC_VAR_INIT(LOCAL_ESPLUS_IDLE),
    .stop_requested = ATOMIC_VAR_INIT(0),
    .worker_finished = ATOMIC_VAR_INIT(1),
    .error_code = ATOMIC_VAR_INIT(0),
    .generation = ATOMIC_VAR_INIT(0),
    .callbacks_inflight = ATOMIC_VAR_INIT(0)
};

static uint64_t monotonic_ns(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

static struct timespec realtime_deadline_ms(unsigned timeout_ms)
{
    struct timespec result;
    clock_gettime(CLOCK_REALTIME, &result);
    result.tv_sec += (time_t)(timeout_ms / 1000u);
    result.tv_nsec += (long)(timeout_ms % 1000u) * 1000000l;
    if (result.tv_nsec >= 1000000000l) {
        ++result.tv_sec;
        result.tv_nsec -= 1000000000l;
    }
    return result;
}

static void set_error(local_esplus_test *test, const char *reason, int code)
{
    pthread_mutex_lock(&test->state_mutex);
    if (test->error[0] == '\0') {
        snprintf(test->error, sizeof(test->error), "%s",
                 reason ? reason : "unknown");
        atomic_store_explicit(&test->error_code, code, memory_order_release);
    }
    pthread_cond_broadcast(&test->state_changed);
    pthread_mutex_unlock(&test->state_mutex);
    if (__atomic_load_n(&test->feeder_initialized, __ATOMIC_ACQUIRE))
        (void)ml_local_test_feeder_stop(&test->feeder);
}

static int wait_for(local_esplus_test *test, int (*predicate)(local_esplus_test *),
                    unsigned timeout_ms)
{
    struct timespec deadline = realtime_deadline_ms(timeout_ms);
    int result = 0;
    pthread_mutex_lock(&test->state_mutex);
    while (!atomic_load_explicit(&test->stop_requested, memory_order_acquire) &&
           atomic_load_explicit(&test->error_code, memory_order_acquire) == 0 &&
           !predicate(test)) {
        int rc = pthread_cond_timedwait(&test->state_changed,
                                        &test->state_mutex, &deadline);
        if (rc != 0) break;
    }
    result = !atomic_load_explicit(&test->stop_requested, memory_order_acquire) &&
             atomic_load_explicit(&test->error_code, memory_order_acquire) == 0 &&
             predicate(test);
    pthread_mutex_unlock(&test->state_mutex);
    return result;
}

static int ready_predicate(local_esplus_test *test)
{
    return test->ready_audio && test->ready_video;
}

static int prepare_predicate(local_esplus_test *test)
{
    return test->prepare_done;
}

static local_esplus_test *callback_owner(void *context)
{
    unsigned generation = (unsigned)(uintptr_t)context;
    if (generation == 0 ||
        generation != atomic_load_explicit(&g_test.generation, memory_order_acquire))
        return NULL;

    atomic_fetch_add_explicit(&g_test.callbacks_inflight, 1, memory_order_acq_rel);
    if (generation != atomic_load_explicit(&g_test.generation, memory_order_acquire)) {
        atomic_fetch_sub_explicit(&g_test.callbacks_inflight, 1, memory_order_acq_rel);
        return NULL;
    }
    return &g_test;
}

static void callback_leave(local_esplus_test *test)
{
    if (test)
        atomic_fetch_sub_explicit(&test->callbacks_inflight, 1, memory_order_acq_rel);
}

static void callback_ready(wmp_esplus_stream_e stream, void *context)
{
    local_esplus_test *test = callback_owner(context);
    if (!test) return;
    if (atomic_load_explicit(&test->stop_requested, memory_order_acquire)) {
        callback_leave(test);
        return;
    }
    pthread_mutex_lock(&test->state_mutex);
    if (stream == WMP_ESPLUS_STREAM_VIDEO) test->ready_video = 1;
    else if (stream == WMP_ESPLUS_STREAM_AUDIO) test->ready_audio = 1;
    pthread_cond_broadcast(&test->state_changed);
    pthread_mutex_unlock(&test->state_mutex);
    callback_leave(test);
}

static void callback_prepared(bool success, void *context)
{
    local_esplus_test *test = callback_owner(context);
    if (!test) return;
    if (atomic_load_explicit(&test->stop_requested, memory_order_acquire)) {
        callback_leave(test);
        return;
    }
    pthread_mutex_lock(&test->state_mutex);
    test->prepare_success = success ? 1 : 0;
    test->prepare_done = 1;
    pthread_cond_broadcast(&test->state_changed);
    pthread_mutex_unlock(&test->state_mutex);
    callback_leave(test);
}

static void callback_error(int error, void *context)
{
    local_esplus_test *test = callback_owner(context);
    if (!test) return;
    set_error(test, "esplus_native_error", error ? error : -1);
    callback_leave(test);
}

static void callback_buffer(wmp_esplus_stream_e stream,
                            wmp_esplus_buffer_status_e status, void *context)
{
    (void)stream;
    (void)status;
    (void)context;
}

static void callback_conflict(void *context)
{
    local_esplus_test *test = callback_owner(context);
    if (!test) return;
    set_error(test, "esplus_resource_conflict", -1);
    callback_leave(test);
}

static void callback_eos(void *context)
{
    (void)context;
}

static void callback_seek(void *context)
{
    (void)context;
}

static void cleanup_payloads(local_esplus_test *test)
{
    free(test->video_packets);
    free(test->audio_packets);
    free(test->video_data);
    free(test->audio_data);
    free(test->converted_audio_data);
    free(test->converted_audio_packets);
    free(test->audio_codec_data);
    test->video_packets = NULL;
    test->audio_packets = NULL;
    test->video_data = NULL;
    test->audio_data = NULL;
    test->converted_audio_data = NULL;
    test->converted_audio_packets = NULL;
    test->converted_audio_size = 0;
    test->converted_audio_count = 0;
    test->pulse_audio_active = 0;
    test->audio_codec_data = NULL;
    test->video_count = test->audio_count = 0;
    test->video_size = test->audio_size = 0;
    test->audio_codec_data_size = 0;
}

static int copy_indexed_stream(const uint8_t *source, size_t source_size,
                               const ml_local_esplus_packet_index *index,
                               size_t count, ml_local_test_stream stream,
                               uint8_t **owned_data,
                               ml_local_test_packet **owned_packets)
{
    uint64_t expected_offset = 0;
    size_t i;
    uint8_t *data_copy;
    ml_local_test_packet *packets;

    if (!source || !source_size || !index || !count ||
        source_size > UINT32_MAX || count > SIZE_MAX / sizeof(*packets))
        return -1;

    data_copy = (uint8_t *)malloc(source_size);
    packets = (ml_local_test_packet *)calloc(count, sizeof(*packets));
    if (!data_copy || !packets) {
        free(data_copy);
        free(packets);
        return -1;
    }
    memcpy(data_copy, source, source_size);

    for (i = 0; i < count; ++i) {
        const ml_local_esplus_packet_index *entry = &index[i];
        if (entry->offset != expected_offset || entry->size == 0 ||
            entry->duration_us <= 0 ||
            (uint64_t)entry->offset > source_size ||
            (uint64_t)entry->size > source_size - entry->offset ||
            (i > 0 && ((stream == ML_LOCAL_TEST_VIDEO &&
                        entry->dts_us < index[i - 1].dts_us) ||
                       (stream == ML_LOCAL_TEST_AUDIO &&
                        entry->pts_us < index[i - 1].pts_us)))) {
            free(data_copy);
            free(packets);
            return -1;
        }
        packets[i].stream = stream;
        packets[i].data = data_copy + entry->offset;
        packets[i].size = entry->size;
        packets[i].pts_us = entry->pts_us;
        packets[i].dts_us = entry->dts_us;
        packets[i].duration_us = entry->duration_us;
        packets[i].keyframe = entry->keyframe != 0;
        packets[i].skip_samples = entry->skip_samples;
        packets[i].discard_padding_samples = entry->discard_padding_samples;
        expected_offset += entry->size;
    }

    if (expected_offset != source_size) {
        free(data_copy);
        free(packets);
        return -1;
    }
    *owned_data = data_copy;
    *owned_packets = packets;
    return 0;
}

static int validate_opus_head(const uint8_t *data, size_t size, int channels)
{
    size_t i;
    unsigned streams, coupled, coded_channels;
    if (!data || size < 19 || memcmp(data, "OpusHead", 8) != 0 ||
        data[8] == 0 || data[9] != channels)
        return 0;
    if (data[18] == 0) return channels == 2 && size == 19;
    if (data[18] != 1 || size != (size_t)(21 + channels)) return 0;
    streams = data[19];
    coupled = data[20];
    coded_channels = streams + coupled;
    if (streams == 0 || coupled > streams || coded_channels > 255) return 0;
    for (i = 0; i < (size_t)channels; ++i) {
        if (data[21 + i] != 255 && data[21 + i] >= coded_channels)
            return 0;
    }
    return 1;
}

static int load_ecore(local_ecore_context *ctx)
{
#define LOAD_ECORE(lib, field, symbol) do { \
    *(void **)(&ctx->field) = dlsym((lib), (symbol)); \
    if (!ctx->field) goto fail; \
} while (0)
    ctx->ecore_lib = dlopen("libecore.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!ctx->ecore_lib) goto fail;
    /* Elementary owns its Ecore_Wl2 integration; keep the legacy backend optional. */
    ctx->ecore_wl2_lib = dlopen("libecore_wl2.so.1", RTLD_NOW | RTLD_LOCAL);
    if (g_test.video_window_priority_enabled &&
        g_test.api.selected_family == WMP_ESPLUS_FAMILY_SET)
        ctx->elementary_lib = dlopen("libelementary.so.1", RTLD_NOW | RTLD_LOCAL);

    LOAD_ECORE(ctx->ecore_lib, ecore_init, "ecore_init");
    LOAD_ECORE(ctx->ecore_lib, ecore_shutdown, "ecore_shutdown");
    LOAD_ECORE(ctx->ecore_lib, main_loop_thread_safe_call_sync,
               "ecore_main_loop_thread_safe_call_sync");
    if (ctx->ecore_wl2_lib) {
        *(void **)(&ctx->ecore_wl2_init) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_init");
        *(void **)(&ctx->ecore_wl2_shutdown) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_shutdown");
        *(void **)(&ctx->display_connect) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_display_connect");
        *(void **)(&ctx->display_disconnect) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_display_disconnect");
        *(void **)(&ctx->window_new) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_window_new");
        *(void **)(&ctx->window_show) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_window_show");
        *(void **)(&ctx->window_alpha_set) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_window_alpha_set");
        *(void **)(&ctx->window_free) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_window_free");
        *(void **)(&ctx->display_flush) = dlsym(ctx->ecore_wl2_lib, "ecore_wl2_display_flush");
        ctx->window_lower = (void (*)(void *))dlsym(ctx->ecore_wl2_lib, "ecore_wl2_window_lower");
        ctx->window_raise = (void (*)(void *))dlsym(ctx->ecore_wl2_lib, "ecore_wl2_window_raise");
        ctx->window_activate = (void (*)(void *))dlsym(ctx->ecore_wl2_lib, "ecore_wl2_window_activate");
        ctx->display_sync = (void (*)(void *))dlsym(ctx->ecore_wl2_lib, "ecore_wl2_display_sync");
    }
    if (ctx->elementary_lib) {
        *(void **)(&ctx->elm_init) = dlsym(ctx->elementary_lib, "elm_init");
        *(void **)(&ctx->elm_shutdown) = dlsym(ctx->elementary_lib, "elm_shutdown");
        *(void **)(&ctx->elm_win_add) = dlsym(ctx->elementary_lib, "elm_win_add");
        *(void **)(&ctx->elm_win_prop_focus_skip_set) = dlsym(ctx->elementary_lib, "elm_win_prop_focus_skip_set");
        *(void **)(&ctx->elm_win_alpha_set) = dlsym(ctx->elementary_lib, "elm_win_alpha_set");
        *(void **)(&ctx->elm_win_raise) = dlsym(ctx->elementary_lib, "elm_win_raise");
        *(void **)(&ctx->elm_win_screen_size_get) = dlsym(ctx->elementary_lib, "elm_win_screen_size_get");
        *(void **)(&ctx->evas_object_resize) = dlsym(ctx->elementary_lib, "evas_object_resize");
        *(void **)(&ctx->evas_object_show) = dlsym(ctx->elementary_lib, "evas_object_show");
        *(void **)(&ctx->evas_object_del) = dlsym(ctx->elementary_lib, "evas_object_del");
    }
    return 0;
fail:
    if (ctx->elementary_lib) dlclose(ctx->elementary_lib);
    if (ctx->ecore_wl2_lib) dlclose(ctx->ecore_wl2_lib);
    if (ctx->ecore_lib) dlclose(ctx->ecore_lib);
    memset(ctx, 0, sizeof(*ctx));
    return -1;
#undef LOAD_ECORE
}

static void *create_window_main(void *opaque)
{
    local_window_request *request = (local_window_request *)opaque;
    local_ecore_context *ctx = &g_test.ecore;
    int video_x, video_y, video_width, video_height;
    int elementary_display_bound = 0;
    wmp_esplus_call_result_t result;

    if (map_video_rect_to_display(request, &video_x, &video_y,
                                 &video_width, &video_height) != 0) {
        request->rc = -5;
        return NULL;
    }

    if (g_test.video_window_priority_enabled &&
        g_test.api.selected_family == WMP_ESPLUS_FAMILY_SET &&
        g_test.api.library && ctx->elementary_lib && ctx->elm_init &&
        ctx->elm_shutdown && ctx->elm_win_add &&
        ctx->elm_win_prop_focus_skip_set && ctx->elm_win_alpha_set &&
        ctx->elm_win_raise && ctx->elm_win_screen_size_get &&
        ctx->evas_object_resize && ctx->evas_object_show && ctx->evas_object_del) {
        int (*set_display)(void *, int, void *) = NULL;
        static char app_name[] = "Moonlight";
        static char *app_argv[] = { app_name, NULL };
        int screen_x = 0, screen_y = 0, screen_width = 0, screen_height = 0;
        *(void **)(&set_display) = dlsym(g_test.api.library, "esplusplayer_set_display");
        if (set_display && ctx->elm_init(1, app_argv) > 0) {
            ctx->elementary_initialized = 1;
            ctx->window = ctx->elm_win_add(NULL, app_name, 1 /* ELM_WIN_BASIC */);
            if (ctx->window) {
                ctx->elm_win_prop_focus_skip_set(ctx->window, 1);
                ctx->elm_win_alpha_set(ctx->window, 1);
                ctx->elm_win_screen_size_get(ctx->window, &screen_x, &screen_y,
                                             &screen_width, &screen_height);
                if (screen_width <= 0 || screen_height <= 0) {
                    screen_width = LOCAL_ESPLUS_DISPLAY_WIDTH;
                    screen_height = LOCAL_ESPLUS_DISPLAY_HEIGHT;
                }
                ctx->evas_object_resize(ctx->window, screen_width, screen_height);
                ctx->evas_object_show(ctx->window);
                ctx->elm_win_raise(ctx->window);
                if (set_display(g_test.player, 1 /* OVERLAY */, ctx->window) == 0) {
                    elementary_display_bound = 1;
                    ctx->elementary_active = 1;
                    result = wmp_esplus_adapter_set_display_mode(
                        &g_test.adapter, LOCAL_ESPLUS_DISPLAY_MODE_DST_ROI);
                    if (result.status == WMP_ESPLUS_CALL_SUCCESS &&
                        wmp_esplus_adapter_has_display_roi(&g_test.adapter)) {
                        result = wmp_esplus_adapter_set_display_roi(
                            &g_test.adapter, video_x, video_y,
                            video_width, video_height);
                        if (result.status == WMP_ESPLUS_CALL_SUCCESS) {
                            request->rc = 0;
                            return NULL;
                        }
                    }
                }
                ctx->evas_object_del(ctx->window);
                ctx->window = NULL;
            }
            ctx->elementary_active = 0;
            ctx->elm_shutdown();
            ctx->elementary_initialized = 0;
            if (elementary_display_bound) {
                request->rc = -9; /* Display was bound, but DST_ROI could not be configured. */
                return NULL;
            }
        }
    }

    if (!ctx->ecore_wl2_init || !ctx->ecore_wl2_shutdown ||
        !ctx->display_connect || !ctx->display_disconnect ||
        !ctx->window_new || !ctx->window_show || !ctx->window_alpha_set ||
        !ctx->window_free || !ctx->display_flush) {
        request->rc = -8;
        return NULL;
    }
    if (ctx->ecore_wl2_init() <= 0) {
        request->rc = -1;
        return NULL;
    }
    ctx->wl2_initialized = 1;
    ctx->display = ctx->display_connect(NULL);
    if (!ctx->display) {
        request->rc = -2;
        return NULL;
    }
    if (ctx->display_sync) ctx->display_sync(ctx->display);
    ctx->window = ctx->window_new(ctx->display, NULL, 0, 0,
                                  video_width, video_height);
    if (!ctx->window) {
        request->rc = -3;
        return NULL;
    }
    /* The Ecore surface is local to the dialog-sized window. Screen
     * placement is applied only by set_display_roi() after DST_ROI. */
    ctx->window_alpha_set(ctx->window, 1);
    ctx->window_show(ctx->window);
    if (ctx->window_raise) ctx->window_raise(ctx->window);
    if (ctx->window_activate) ctx->window_activate(ctx->window);
    ctx->display_flush(ctx->display);
    if (ctx->display_sync) ctx->display_sync(ctx->display);

    result = wmp_esplus_adapter_set_ecore_display(
        &g_test.adapter, 1 /* OVERLAY */, ctx->window,
        0, 0, video_width, video_height);
    if (result.status != WMP_ESPLUS_CALL_SUCCESS) {
        request->rc = -4;
        return NULL;
    }
    result = wmp_esplus_adapter_set_display_mode(
        &g_test.adapter, LOCAL_ESPLUS_DISPLAY_MODE_DST_ROI /* DST_ROI */);
    if (result.status != WMP_ESPLUS_CALL_SUCCESS) {
        request->rc = 1;
        return NULL;
    }

    /* ESPlus stores the ROI only after DST_ROI has been selected. */
    if (!wmp_esplus_adapter_has_display_roi(&g_test.adapter)) {
        request->rc = -6;
        return NULL;
    }
    result = wmp_esplus_adapter_set_display_roi(
        &g_test.adapter, video_x, video_y, video_width, video_height);
    request->rc = result.status == WMP_ESPLUS_CALL_SUCCESS ? 0 : -7;
    return NULL;
}

static void *reveal_window_main(void *opaque)
{
    local_ecore_context *ctx = (local_ecore_context *)opaque;
    if (!ctx || !ctx->window) return NULL;
    /* Keep the native local-test surface above the Moonlight UI. */
    if (ctx->elementary_active) {
        ctx->elm_win_alpha_set(ctx->window, 1);
        ctx->elm_win_raise(ctx->window);
    } else {
        ctx->window_alpha_set(ctx->window, 1);
        if (ctx->display) ctx->display_flush(ctx->display);
    }
    return NULL;
}

static void *destroy_window_main(void *opaque)
{
    local_ecore_context *ctx = (local_ecore_context *)opaque;
    if (!ctx) return NULL;
    if (ctx->window) {
        if (ctx->elementary_active && ctx->evas_object_del)
            ctx->evas_object_del(ctx->window);
        else if (ctx->window_free)
            ctx->window_free(ctx->window);
        ctx->window = NULL;
    }
    if (ctx->elementary_initialized && ctx->elm_shutdown) {
        ctx->elm_shutdown();
        ctx->elementary_initialized = 0;
    }
    ctx->elementary_active = 0;
    if (ctx->display) {
        ctx->display_disconnect(ctx->display);
        ctx->display = NULL;
    }
    if (ctx->wl2_initialized) {
        ctx->ecore_wl2_shutdown();
        ctx->wl2_initialized = 0;
    }
    return NULL;
}

static int create_video_window(local_esplus_test *test)
{
    local_window_request request;
    int init_result;
    if (load_ecore(&test->ecore) != 0) return -1;
    init_result = test->ecore.ecore_init();
    if (init_result <= 0) return -2;
    test->ecore.ecore_initialized = 1;
    request.x = test->video_x;
    request.y = test->video_y;
    request.width = test->video_width;
    request.height = test->video_height;
    request.viewport_width = test->viewport_width;
    request.viewport_height = test->viewport_height;
    request.rc = -99;
    test->ecore.main_loop_thread_safe_call_sync(create_window_main, &request);
    if (request.rc < 0) return request.rc;
    return 0;
}

static void destroy_video_window(local_esplus_test *test)
{
    if (test->ecore.ecore_lib && test->ecore.main_loop_thread_safe_call_sync &&
        (test->ecore.window || test->ecore.display || test->ecore.wl2_initialized))
        test->ecore.main_loop_thread_safe_call_sync(destroy_window_main, &test->ecore);
    if (test->ecore.ecore_initialized && test->ecore.ecore_shutdown)
        test->ecore.ecore_shutdown();
    if (test->ecore.elementary_lib) dlclose(test->ecore.elementary_lib);
    if (test->ecore.ecore_wl2_lib) dlclose(test->ecore.ecore_wl2_lib);
    if (test->ecore.ecore_lib) dlclose(test->ecore.ecore_lib);
    memset(&test->ecore, 0, sizeof(test->ecore));
}

static int submit_native_packet(local_esplus_test *test,
                                const ml_local_test_packet *packet)
{
    wmp_esplus_packet_t native_packet;
    wmp_esplus_submit_result_t result;
    uint64_t deadline;
    int64_t relative_pts;

    relative_pts = packet->pts_us - test->timestamp_origin_us;
    if (relative_pts < 0 || (uint64_t)relative_pts > UINT64_MAX / 1000ull ||
        packet->duration_us <= 0 ||
        (uint64_t)packet->duration_us > UINT64_MAX / 1000ull)
        return -1;

    memset(&native_packet, 0, sizeof(native_packet));
    native_packet.type = packet->stream == ML_LOCAL_TEST_VIDEO
        ? WMP_ESPLUS_STREAM_VIDEO : WMP_ESPLUS_STREAM_AUDIO;
    native_packet.data = packet->data;
    native_packet.size = packet->size;
    native_packet.pts_ns = (uint64_t)relative_pts * 1000ull;
    native_packet.duration_ns = (uint64_t)packet->duration_us * 1000ull;

    deadline = monotonic_ns() +
        (uint64_t)LOCAL_ESPLUS_BACKPRESSURE_TIMEOUT_MS * 1000000ull;
    do {
        result = wmp_esplus_adapter_submit(&test->adapter, &native_packet);
        if (result.status == WMP_ESPLUS_SUBMIT_SUCCESS) {
            if (packet->stream == ML_LOCAL_TEST_VIDEO &&
                !__atomic_exchange_n(&test->video_submitted, 1, __ATOMIC_ACQ_REL)) {
                if (test->ecore.main_loop_thread_safe_call_sync)
                    test->ecore.main_loop_thread_safe_call_sync(
                        reveal_window_main, &test->ecore);
            }
            return 0;
        }
        if (result.status != WMP_ESPLUS_SUBMIT_BACKPRESSURE)
            break;
        if (atomic_load_explicit(&test->stop_requested, memory_order_acquire))
            return -1;
        {
            struct timespec pause = { 0, 2000000 };
            nanosleep(&pause, NULL);
        }
    } while (monotonic_ns() < deadline);

    set_error(test, "esplus_packet_submit_failed", result.raw_status);
    return -1;
}

static int submit_audio_packet(local_esplus_test *test,
                                const ml_local_test_packet *packet)
{
    if (test->audio_route.output_format == ML_AUDIO_OUTPUT_PULSEAUDIO) {
        const int16_t *pcm = NULL;
        int samples_per_channel = 0;
        if (!test->pulse_audio_active || packet->size > INT_MAX ||
            dolby_pcm_decoder_process_with_trim(
                packet->data, (int)packet->size, 0,
                packet->skip_samples, packet->discard_padding_samples,
                &pcm, &samples_per_channel) != 0)
            return -1;
        if (samples_per_channel > 0 && pcm != NULL &&
            pulseaudio_backend_write(pcm, samples_per_channel) != 0)
            return -1;
        return 0;
    }
    return submit_native_packet(test, packet);
}

static int submit_packet(void *opaque, const ml_local_test_packet *packet)
{
    local_esplus_test *test = (local_esplus_test *)opaque;
    size_t i;
    wmp_esplus_call_result_t start_result;

    if (!test || !packet ||
        atomic_load_explicit(&test->stop_requested, memory_order_acquire) ||
        atomic_load_explicit(&test->error_code, memory_order_acquire) != 0)
        return -1;

    /*
     * Keep audio behind the first post-prepare video packet, matching the
     * streaming player's start hand-off. Preserve early audio packets and
     * submit them with their original PTS immediately after start succeeds.
     */
    if (test->prepared && !test->started &&
        packet->stream == ML_LOCAL_TEST_AUDIO) {
        if (test->pending_audio_count >=
            sizeof(test->pending_audio) / sizeof(test->pending_audio[0])) {
            set_error(test, "esplus_audio_preroll_queue_full", -1);
            return -1;
        }
        test->pending_audio[test->pending_audio_count++] = packet;
        return 0;
    }

    if (test->prepared && !test->started &&
        packet->stream == ML_LOCAL_TEST_VIDEO) {
        start_result = wmp_esplus_adapter_start(&test->adapter);
        if (start_result.status != WMP_ESPLUS_CALL_SUCCESS) {
            set_error(test, "esplus_start_failed", start_result.raw_status);
            return -1;
        }
        test->started = 1;
        for (i = 0; i < test->pending_audio_count; ++i) {
            if (submit_audio_packet(test, test->pending_audio[i]) != 0)
                return -1;
        }
        test->pending_audio_count = 0;
    }

    {
        int result = packet->stream == ML_LOCAL_TEST_AUDIO
            ? submit_audio_packet(test, packet)
            : submit_native_packet(test, packet);
        if (result == 0 && packet->stream == ML_LOCAL_TEST_VIDEO && test->started) {
            /* RUNNING begins only after ESPlus accepts its first video packet. */
            int expected_state = LOCAL_ESPLUS_STARTING;
            (void)atomic_compare_exchange_strong_explicit(
                &test->state, &expected_state, LOCAL_ESPLUS_RUNNING,
                memory_order_acq_rel, memory_order_acquire);
        }
        return result;
    }
}

enum {
    LOCAL_ESPLUS_LOW_LATENCY_AUDIO = 0x0001,
    LOCAL_ESPLUS_LOW_LATENCY_VIDEO = 0x0010,
    LOCAL_ESPLUS_LOW_LATENCY_DISABLE_SYNC = 0x0100,
    LOCAL_ESPLUS_LOW_LATENCY_DISABLE_PREROLL = 0x0200,
    LOCAL_ESPLUS_LOW_LATENCY_GAME_MODE = 0x2000
};

static void configure_player_options(local_esplus_test *test,
                                     int legacy_mode, int game_mode,
                                     int audio_sync, int video_sync)
{
    int modern_mode;
    int selected_mode;
    int raw_status = INT_MIN;
    wmp_esplus_call_result_t result;

    test->disable_preroll = 0;
    if (test->api.selected_family != WMP_ESPLUS_FAMILY_SET)
        return;

    modern_mode = LOCAL_ESPLUS_LOW_LATENCY_VIDEO |
        LOCAL_ESPLUS_LOW_LATENCY_DISABLE_PREROLL |
        (game_mode ? LOCAL_ESPLUS_LOW_LATENCY_GAME_MODE : 0) |
        (audio_sync ? LOCAL_ESPLUS_LOW_LATENCY_AUDIO : 0) |
        (video_sync ? 0 : LOCAL_ESPLUS_LOW_LATENCY_DISABLE_SYNC);
    selected_mode = legacy_mode ? 0 : modern_mode;

    result = wmp_esplus_adapter_set_low_latency_mode(
        &test->adapter, selected_mode, &raw_status);
    if (result.status != WMP_ESPLUS_CALL_SUCCESS &&
        result.status != WMP_ESPLUS_CALL_MISSING_FUNCTION &&
        result.status != WMP_ESPLUS_CALL_NOT_SUPPORTED &&
        result.status != WMP_ESPLUS_CALL_INVALID_ARGUMENT &&
        !legacy_mode && game_mode) {
        selected_mode = modern_mode & ~LOCAL_ESPLUS_LOW_LATENCY_GAME_MODE;
        result = wmp_esplus_adapter_set_low_latency_mode(
            &test->adapter, selected_mode, &raw_status);
    }
    if (result.status == WMP_ESPLUS_CALL_SUCCESS &&
        (selected_mode & LOCAL_ESPLUS_LOW_LATENCY_DISABLE_PREROLL))
        test->disable_preroll = 1;
}

static int register_streams(local_esplus_test *test)
{
    wmp_esplus_video_info_t video_info;
    wmp_esplus_audio_info_t audio_info;
    wmp_esplus_call_result_t result;

    memset(&video_info, 0, sizeof(video_info));
    video_info.mime_type = WMP_ESPLUS_VIDEO_MIME_H264;
    video_info.width = (uint32_t)test->video.width;
    video_info.height = (uint32_t)test->video.height;
    video_info.max_width = video_info.width;
    video_info.max_height = video_info.height;
    video_info.frame_rate_num = (uint32_t)test->video.fps;
    video_info.frame_rate_den = 1;
    video_info.stride = video_info.width;
    video_info.slice_height = video_info.height;
    video_info.frame_rate = (uint32_t)test->video.fps;
    video_info.interlaced = 0;
    result = wmp_esplus_adapter_set_video_info(&test->adapter, &video_info);
    if (result.status != WMP_ESPLUS_CALL_SUCCESS) {
        set_error(test, "esplus_video_registration_failed", result.raw_status);
        return -1;
    }

    if (test->audio_route.output_format == ML_AUDIO_OUTPUT_PULSEAUDIO) {
        pthread_mutex_lock(&test->state_mutex);
        test->ready_audio = 1; /* PulseAudio is the output route; ESPlus has no audio track. */
        pthread_cond_broadcast(&test->state_changed);
        pthread_mutex_unlock(&test->state_mutex);
        return 0;
    }

    memset(&audio_info, 0, sizeof(audio_info));
    switch (test->audio_route.output_format) {
    case ML_AUDIO_OUTPUT_AC3:
        audio_info.mime_type = WMP_ESPLUS_AUDIO_MIME_AC3;
        audio_info.bitrate = 384000u;
        break;
    case ML_AUDIO_OUTPUT_EAC3:
        audio_info.mime_type = WMP_ESPLUS_AUDIO_MIME_EAC3;
        audio_info.bitrate = 384000u;
        break;
    case ML_AUDIO_OUTPUT_PCM_S16:
        audio_info.mime_type = WMP_ESPLUS_AUDIO_MIME_PCM_S16LE;
        break;
    case ML_AUDIO_OUTPUT_OPUS:
        audio_info.mime_type = WMP_ESPLUS_AUDIO_MIME_OPUS;
        break;
    default:
        set_error(test, "esplus_audio_output_format_not_supported",
                  test->audio_route.output_format);
        return -1;
    }
    audio_info.channels = (uint32_t)test->audio_route.output_channels;
    audio_info.sample_rate = (uint32_t)test->audio_route.output_sample_rate;
    audio_info.codec_data = test->audio_route.output_format == ML_AUDIO_OUTPUT_OPUS
        ? test->audio_codec_data : NULL;
    audio_info.codec_data_size = test->audio_route.output_format == ML_AUDIO_OUTPUT_OPUS
        ? (uint32_t)test->audio_codec_data_size : 0u;
    result = wmp_esplus_adapter_set_audio_info(&test->adapter, &audio_info);
    if (result.status != WMP_ESPLUS_CALL_SUCCESS) {
        set_error(test, "esplus_audio_registration_failed", result.raw_status);
        return -1;
    }
    return 0;
}

static int64_t feeder_clock_us(const ml_local_test_packet *packet)
{
    return packet->stream == ML_LOCAL_TEST_VIDEO ? packet->dts_us : packet->pts_us;
}

/*
 * Match the normal ESPlus startup contract when DisablePreroll is not active:
 * queue an IDR plus two following video access units and the audio packets
 * whose presentation times fall within that video preroll before prepare_async.
 * All submissions still happen on this dedicated worker, never the main thread.
 */
static int prime_preroll(local_esplus_test *test,
                         size_t *video_start, size_t *audio_start)
{
    const size_t video_prime_count = test->video_count < 3
        ? test->video_count : 3;
    size_t audio_prime_count = 0;
    size_t audio_packet_count = 0;
    const ml_local_test_packet *audio_packets =
        audio_packets_for_feeder(test, &audio_packet_count);
    size_t vi = 0, ai = 0;
    int64_t video_preroll_end;

    if (video_prime_count < 3 || !test->video_packets[0].keyframe)
        return -1;
    video_preroll_end = test->video_count > video_prime_count
        ? test->video_packets[video_prime_count].dts_us
        : test->video_packets[video_prime_count - 1].dts_us;
    if (test->audio_route.output_format != ML_AUDIO_OUTPUT_PULSEAUDIO) {
        while (audio_prime_count < audio_packet_count &&
               audio_packets[audio_prime_count].pts_us <= video_preroll_end)
            ++audio_prime_count;
        if (audio_prime_count == 0) return -1;
    }

    while (vi < video_prime_count || ai < audio_prime_count) {
        const ml_local_test_packet *packet;
        if (vi >= video_prime_count) {
            packet = &audio_packets[ai++];
        } else if (ai >= audio_prime_count) {
            packet = &test->video_packets[vi++];
        } else if (feeder_clock_us(&test->video_packets[vi]) <=
                   feeder_clock_us(&audio_packets[ai])) {
            packet = &test->video_packets[vi++];
        } else {
            packet = &test->audio_packets[ai++];
        }
        if (submit_packet(test, packet) != 0) return -1;
    }

    *video_start = video_prime_count;
    *audio_start = audio_prime_count;
    return 0;
}

static void teardown_player(local_esplus_test *test)
{
    unsigned generation = atomic_fetch_add_explicit(
        &test->generation, 1, memory_order_acq_rel) + 1;
    if (generation == 0)
        (void)atomic_fetch_add_explicit(&test->generation, 1, memory_order_acq_rel);

    while (atomic_load_explicit(&test->callbacks_inflight, memory_order_acquire) != 0) {
        struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }

    pthread_mutex_lock(&test->feeder_mutex);
    if (__atomic_load_n(&test->feeder_initialized, __ATOMIC_ACQUIRE)) {
        (void)ml_local_test_feeder_stop(&test->feeder);
        (void)ml_local_test_feeder_join(&test->feeder);
        ml_local_test_feeder_destroy(&test->feeder);
        __atomic_store_n(&test->feeder_initialized, 0, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&test->feeder_mutex);

    if (test->player) {
        (void)wmp_esplus_adapter_stop(&test->adapter);
        (void)wmp_esplus_adapter_close(&test->adapter);
        if (test->api.destroy)
            (void)wmp_esplus_adapter_destroy(&test->adapter);
        test->player = NULL;
    }
    if (test->bound) {
        wmp_esplus_adapter_unbind(&test->adapter);
        test->bound = 0;
    }
    if (test->api.library) wmp_esplus_close(&test->api);
    test->started = 0;
    test->prepared = 0;
    test->pending_audio_count = 0;
    destroy_video_window(test);
    if (test->pulse_audio_active) {
        pulseaudio_backend_close();
        test->pulse_audio_active = 0;
    }
    dolby_pcm_decoder_cleanup();
    opus_eac3_transcoder_cleanup();
    cleanup_payloads(test);
}

static void *worker_main(void *opaque)
{
    local_esplus_test *test = (local_esplus_test *)opaque;
    char report[2048];
    wmp_esplus_probe_result_e probe;
    wmp_esplus_callbacks_t callbacks;
    wmp_esplus_call_result_t result;
    ml_local_test_feeder_config feeder_config;
    size_t feeder_video_start = 0, feeder_audio_start = 0;
    int success = 0;

    if (atomic_load_explicit(&test->stop_requested, memory_order_acquire))
        goto done;
    memset(&test->api, 0, sizeof(test->api));
    memset(&test->adapter, 0, sizeof(test->adapter));
    memset(report, 0, sizeof(report));
    probe = wmp_esplus_probe(&test->api, report, sizeof(report));
    if (probe != WMP_ESPLUS_PROBE_OK) {
        set_error(test, "esplus_probe_failed", (int)probe);
        goto done;
    }
    if (test->audio_route.output_format == ML_AUDIO_OUTPUT_PULSEAUDIO) {
        if (pulseaudio_backend_probe() != 0) {
            set_error(test, "pulseaudio_backend_unavailable", -1);
            goto done;
        }
        test->audio_route.runtime_requirements &= ~ML_AUDIO_REQUIRE_PULSEAUDIO;
    }

    test->player = wmp_esplus_adapter_create(&test->api);
    if (!test->player) {
        set_error(test, "esplus_create_failed", -1);
        goto done;
    }

    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.error = callback_error;
    callbacks.buffer_status = callback_buffer;
    callbacks.resource_conflicted = callback_conflict;
    callbacks.eos = callback_eos;
    callbacks.seek_done = callback_seek;
    callbacks.ready_to_prepare = callback_ready;
    callbacks.prepare_async_done = callback_prepared;
    test->bound = 1; /* Retain/unbind adapter storage even after a partial SET bind. */
    if (wmp_esplus_adapter_bind(&test->adapter, &test->api, test->player,
                                &callbacks,
                                (void *)(uintptr_t)atomic_load_explicit(
                                    &test->generation, memory_order_acquire)) != 0) {
        set_error(test, "esplus_callback_bind_failed", -1);
        goto done;
    }

    result = wmp_esplus_adapter_open(&test->adapter);
    if (result.status != WMP_ESPLUS_CALL_SUCCESS) {
        set_error(test, "esplus_open_failed", result.raw_status);
        goto done;
    }
    configure_player_options(test, test->legacy_mode_enabled,
                             test->game_mode_enabled,
                             test->audio_sync_enabled,
                             test->video_sync_enabled);

    if (create_video_window(test) != 0) {
        set_error(test, "esplus_video_window_failed", -1);
        goto done;
    }
    if (register_streams(test) != 0) goto done;

    /* Successful SET/ADD registration is the firmware's capability response
     * for the exact output codec selected by the shared route policy. */
    switch (test->audio_route.output_format) {
    case ML_AUDIO_OUTPUT_OPUS:
        test->audio_route.runtime_requirements &= ~ML_AUDIO_REQUIRE_ESPLUS_OPUS;
        break;
    case ML_AUDIO_OUTPUT_AC3:
        test->audio_route.runtime_requirements &= ~ML_AUDIO_REQUIRE_ESPLUS_AC3;
        break;
    case ML_AUDIO_OUTPUT_EAC3:
        test->audio_route.runtime_requirements &= ~ML_AUDIO_REQUIRE_ESPLUS_EAC3;
        break;
    case ML_AUDIO_OUTPUT_PCM_S16:
        test->audio_route.runtime_requirements &= ~ML_AUDIO_REQUIRE_ESPLUS_PCM;
        break;
    case ML_AUDIO_OUTPUT_PULSEAUDIO:
        /* PulseAudio capability was independently probed before player setup. */
        break;
    default:
        set_error(test, "audio_output_format_not_supported",
                  test->audio_route.output_format);
        goto done;
    }
    if (test->audio_route.runtime_requirements != 0) {
        set_error(test, "audio_route_capability_unverified",
                  (int)test->audio_route.runtime_requirements);
        goto done;
    }
    /* Converter and output initialization follows successful capability checks. */
    if (prepare_audio_route(test) != 0) {
        set_error(test, "audio_route_prepare_failed",
                  test->audio_route.processing);
        goto done;
    }

    if (!test->disable_preroll) {
        if (!wait_for(test, ready_predicate, LOCAL_ESPLUS_SETUP_TIMEOUT_MS)) {
            if (!atomic_load_explicit(&test->stop_requested, memory_order_acquire) &&
                atomic_load_explicit(&test->error_code, memory_order_acquire) == 0)
                set_error(test, "esplus_ready_to_prepare_timeout", -1);
            goto done;
        }
        if (prime_preroll(test, &feeder_video_start, &feeder_audio_start) != 0) {
            if (atomic_load_explicit(&test->error_code, memory_order_acquire) == 0 &&
                !atomic_load_explicit(&test->stop_requested, memory_order_acquire))
                set_error(test, "esplus_preroll_submit_failed", -1);
            goto done;
        }
    }

    result = wmp_esplus_adapter_prepare_async(&test->adapter);
    if (result.status != WMP_ESPLUS_CALL_SUCCESS) {
        set_error(test, "esplus_prepare_async_failed", result.raw_status);
        goto done;
    }
    if (!wait_for(test, prepare_predicate, LOCAL_ESPLUS_SETUP_TIMEOUT_MS)) {
        if (!atomic_load_explicit(&test->stop_requested, memory_order_acquire) &&
            atomic_load_explicit(&test->error_code, memory_order_acquire) == 0)
            set_error(test, "esplus_prepare_timeout", -1);
        goto done;
    }
    if (!test->prepare_success) {
        set_error(test, "esplus_prepare_rejected", -1);
        goto done;
    }
    test->prepared = 1;
    test->pending_audio_count = 0;

    if (atomic_load_explicit(&test->stop_requested, memory_order_acquire))
        goto done;

    memset(&feeder_config, 0, sizeof(feeder_config));
    feeder_config.video = test->video_packets + feeder_video_start;
    feeder_config.video_count = test->video_count - feeder_video_start;
    {
        size_t audio_packet_count = 0;
        const ml_local_test_packet *audio_packets =
            audio_packets_for_feeder(test, &audio_packet_count);
        feeder_config.audio = audio_packets + feeder_audio_start;
        feeder_config.audio_count = audio_packet_count - feeder_audio_start;
    }
    feeder_config.submit = submit_packet;
    feeder_config.userdata = test;
    pthread_mutex_lock(&test->feeder_mutex);
    if (ml_local_test_feeder_init(&test->feeder) != 0) {
        pthread_mutex_unlock(&test->feeder_mutex);
        set_error(test, "local_feeder_init_failed", -1);
        goto done;
    }
    __atomic_store_n(&test->feeder_initialized, 1, __ATOMIC_RELEASE);
    if (ml_local_test_feeder_start(&test->feeder, &feeder_config) != 0) {
        pthread_mutex_unlock(&test->feeder_mutex);
        set_error(test, "local_feeder_start_failed", -1);
        goto done;
    }
    pthread_mutex_unlock(&test->feeder_mutex);
    if (ml_local_test_feeder_join(&test->feeder) != 0 ||
        test->feeder.result < 0) {
        if (!atomic_load_explicit(&test->stop_requested, memory_order_acquire))
            set_error(test, "local_feeder_failed", test->feeder.result);
        goto done;
    }
    success = !atomic_load_explicit(&test->stop_requested, memory_order_acquire) &&
              atomic_load_explicit(&test->error_code, memory_order_acquire) == 0 &&
              test->started &&
              __atomic_load_n(&test->video_submitted, __ATOMIC_ACQUIRE);

done:
    teardown_player(test);
    if (success) atomic_store_explicit(&test->state, LOCAL_ESPLUS_FINISHED,
                                       memory_order_release);
    else if (atomic_load_explicit(&test->stop_requested, memory_order_acquire))
        atomic_store_explicit(&test->state, LOCAL_ESPLUS_FINISHED, memory_order_release);
    else atomic_store_explicit(&test->state, LOCAL_ESPLUS_FAILED,
                               memory_order_release);
    atomic_store_explicit(&test->worker_finished, 1, memory_order_release);
    return NULL;
}

typedef struct {
    size_t offset;
    size_t size;
    int64_t pts_us;
    int64_t duration_us;
} local_audio_output_desc;

static int64_t samples_to_us(uint64_t samples)
{
    return (int64_t)((samples * 1000000ull + 24000ull) / 48000ull);
}

static int build_opus_configuration(local_esplus_test *test,
                                    OPUS_MULTISTREAM_CONFIGURATION *config)
{
    const uint8_t *head;
    uint64_t frame_sample_numerator;
    int input_channels;
    if (!test || !config || !test->audio_codec_data ||
        test->audio_codec_data_size < 27 || test->audio_count == 0)
        return -1;
    head = test->audio_codec_data;
    input_channels = head[9];
    frame_sample_numerator =
        (uint64_t)test->audio_packets[0].duration_us * 48000ull;
    if (frame_sample_numerator == 0 ||
        frame_sample_numerator % 1000000ull != 0)
        return -1;

    memset(config, 0, sizeof(*config));
    config->sampleRate = 48000;
    config->channelCount = input_channels;
    config->samplesPerFrame = (int)(frame_sample_numerator / 1000000ull);
    config->streams = head[19];
    config->coupledStreams = head[20];
    if (!MoonlightRestoreFfmpegOpusMapping(
            head + 21, config->mapping, input_channels,
            config->streams + config->coupledStreams))
        return -1;
    return 0;
}

static int append_converted_audio(
    local_esplus_test *test, local_audio_output_desc **descriptors,
    size_t *descriptor_count, size_t *descriptor_capacity,
    const uint8_t *data, size_t size, int64_t pts_us, int64_t duration_us)
{
    uint8_t *grown_data;
    local_audio_output_desc *grown_descriptors;
    size_t new_size;
    if (!test || !descriptors || !descriptor_count || !descriptor_capacity ||
        !data || size == 0 || duration_us <= 0 ||
        size > SIZE_MAX - test->converted_audio_size)
        return -1;
    if (*descriptor_count == *descriptor_capacity) {
        size_t capacity = *descriptor_capacity ? *descriptor_capacity * 2 : 32;
        if (capacity < *descriptor_capacity ||
            capacity > SIZE_MAX / sizeof(**descriptors))
            return -1;
        grown_descriptors = (local_audio_output_desc *)realloc(
            *descriptors, capacity * sizeof(**descriptors));
        if (!grown_descriptors) return -1;
        *descriptors = grown_descriptors;
        *descriptor_capacity = capacity;
    }
    new_size = test->converted_audio_size + size;
    grown_data = (uint8_t *)realloc(test->converted_audio_data, new_size);
    if (!grown_data) return -1;
    test->converted_audio_data = grown_data;
    memcpy(test->converted_audio_data + test->converted_audio_size, data, size);
    (*descriptors)[*descriptor_count].offset = test->converted_audio_size;
    (*descriptors)[*descriptor_count].size = size;
    (*descriptors)[*descriptor_count].pts_us = pts_us;
    (*descriptors)[*descriptor_count].duration_us = duration_us;
    ++(*descriptor_count);
    test->converted_audio_size = new_size;
    return 0;
}

static int finish_converted_audio(local_esplus_test *test,
                                  const local_audio_output_desc *descriptors,
                                  size_t descriptor_count)
{
    size_t i;
    if (!test || !descriptors || descriptor_count == 0 ||
        descriptor_count > SIZE_MAX / sizeof(*test->converted_audio_packets))
        return -1;
    test->converted_audio_packets = (ml_local_test_packet *)calloc(
        descriptor_count, sizeof(*test->converted_audio_packets));
    if (!test->converted_audio_packets) return -1;
    test->converted_audio_count = descriptor_count;
    for (i = 0; i < descriptor_count; ++i) {
        ml_local_test_packet *packet = &test->converted_audio_packets[i];
        packet->stream = ML_LOCAL_TEST_AUDIO;
        packet->data = test->converted_audio_data + descriptors[i].offset;
        packet->size = descriptors[i].size;
        packet->pts_us = descriptors[i].pts_us;
        packet->dts_us = descriptors[i].pts_us;
        packet->duration_us = descriptors[i].duration_us;
    }
    return 0;
}

static int prepare_audio_route(local_esplus_test *test)
{
    const int processing = test->audio_route.processing;
    const int output_format = test->audio_route.output_format;
    const int output_channels = test->audio_route.output_channels;
    local_audio_output_desc *descriptors = NULL;
    size_t descriptor_count = 0, descriptor_capacity = 0, i;
    int rc = -1;

    if (output_format == ML_AUDIO_OUTPUT_NONE || output_channels <= 0)
        return -1;
    if (processing == ML_AUDIO_PROCESS_NONE)
        return output_format == ML_AUDIO_OUTPUT_OPUS ||
            output_format == ML_AUDIO_OUTPUT_AC3 ||
            output_format == ML_AUDIO_OUTPUT_EAC3 ? 0 : -1;

    if (output_format == ML_AUDIO_OUTPUT_PULSEAUDIO) {
        /* Confirm and open the actual output device before initializing its
         * decoder. Any decoder failure closes this provisional sink. */
        if (pulseaudio_backend_open(48000, output_channels, NULL, NULL) != 0)
            goto done;
        test->pulse_audio_active = 1;
        if (processing == ML_AUDIO_PROCESS_OPUS_TO_PULSEAUDIO) {
            OPUS_MULTISTREAM_CONFIGURATION config;
            if (build_opus_configuration(test, &config) != 0 ||
                dolby_pcm_decoder_init_pulseaudio_opus_with_preskip(
                    &config, output_channels, 48000,
                    test->opus_pre_skip_samples) != 0)
                goto done;
        } else if ((processing == ML_AUDIO_PROCESS_AC3_TO_PULSEAUDIO ||
                   processing == ML_AUDIO_PROCESS_EAC3_TO_PULSEAUDIO)) {
            if (dolby_pcm_decoder_init_pulseaudio(
                    processing == ML_AUDIO_PROCESS_EAC3_TO_PULSEAUDIO ? 1 : 0,
                    output_channels, 48000) != 0)
                goto done;
        } else {
            goto done;
        }
        if (dolby_pcm_decoder_set_upmix_enabled(test->upmix_enabled) != 0)
            goto done;
        rc = 0;
        goto done;
    }

    if (output_format == ML_AUDIO_OUTPUT_EAC3 &&
        processing == ML_AUDIO_PROCESS_OPUS_TO_EAC3) {
        OPUS_MULTISTREAM_CONFIGURATION config;
        const uint8_t *encoded_data[8];
        int encoded_sizes[8];
        int encoded_count;
        int frame_samples;
        uint64_t output_frame_index = 0;
        int64_t first_valid_pts;
        if (build_opus_configuration(test, &config) != 0 ||
            opus_eac3_transcoder_init_with_preskip(
                &config, output_channels, test->opus_pre_skip_samples) != 0)
            goto done;
        if (opus_eac3_transcoder_set_upmix_enabled(test->upmix_enabled) != 0)
            goto done;
        frame_samples = opus_eac3_transcoder_frame_samples();
        if (frame_samples <= 0) goto done;
        first_valid_pts = test->audio_packets[0].pts_us +
            samples_to_us((uint64_t)test->opus_pre_skip_samples +
                          test->audio_packets[0].skip_samples);
        for (i = 0; i < test->audio_count; ++i) {
            const ml_local_test_packet *input = &test->audio_packets[i];
            int packet_index;
            if (atomic_load_explicit(&test->stop_requested, memory_order_acquire))
                goto done;
            if (input->size > INT_MAX) goto done;
            encoded_count = 0;
            if (opus_eac3_transcoder_process_with_trim(
                    input->data, (int)input->size, 0,
                    input->skip_samples, input->discard_padding_samples,
                    encoded_data, encoded_sizes, 8, &encoded_count) != 0)
                goto done;
            for (packet_index = 0; packet_index < encoded_count; ++packet_index) {
                int64_t pts_us = first_valid_pts +
                    samples_to_us(output_frame_index * (uint64_t)frame_samples);
                int64_t duration_us = samples_to_us((uint64_t)frame_samples);
                if (encoded_sizes[packet_index] <= 0 ||
                    append_converted_audio(test, &descriptors,
                        &descriptor_count, &descriptor_capacity,
                        encoded_data[packet_index],
                        (size_t)encoded_sizes[packet_index],
                        pts_us, duration_us) != 0)
                    goto done;
                ++output_frame_index;
            }
        }
    } else if (output_format == ML_AUDIO_OUTPUT_PCM_S16 &&
        (processing == ML_AUDIO_PROCESS_OPUS_TO_PCM ||
         processing == ML_AUDIO_PROCESS_AC3_TO_PCM ||
         processing == ML_AUDIO_PROCESS_EAC3_TO_PCM)) {
        OPUS_MULTISTREAM_CONFIGURATION config;
        const int is_opus = processing == ML_AUDIO_PROCESS_OPUS_TO_PCM;
        if (is_opus) {
            if (build_opus_configuration(test, &config) != 0 ||
                dolby_pcm_decoder_init_opus_with_preskip(
                    &config, output_channels, test->opus_pre_skip_samples) != 0)
                goto done;
        } else if (dolby_pcm_decoder_init(
                       processing == ML_AUDIO_PROCESS_EAC3_TO_PCM ? 1 : 0,
                       output_channels) != 0) {
            goto done;
        }
        if (dolby_pcm_decoder_set_upmix_enabled(test->upmix_enabled) != 0)
            goto done;
        for (i = 0; i < test->audio_count; ++i) {
            const ml_local_test_packet *input = &test->audio_packets[i];
            const int16_t *pcm = NULL;
            int samples_per_channel = 0;
            size_t pcm_bytes;
            uint64_t trim_samples;
            int64_t pts_us, duration_us;
            if (atomic_load_explicit(&test->stop_requested, memory_order_acquire))
                goto done;
            if (input->size > INT_MAX ||
                dolby_pcm_decoder_process_with_trim(
                    input->data, (int)input->size, 0,
                    input->skip_samples, input->discard_padding_samples,
                    &pcm, &samples_per_channel) != 0)
                goto done;
            if (samples_per_channel <= 0) continue;
            if (!pcm || (size_t)samples_per_channel >
                SIZE_MAX / ((size_t)output_channels * sizeof(int16_t)))
                goto done;
            pcm_bytes = (size_t)samples_per_channel *
                (size_t)output_channels * sizeof(int16_t);
            trim_samples = input->skip_samples +
                ((is_opus && i == 0) ? test->opus_pre_skip_samples : 0);
            pts_us = input->pts_us + samples_to_us(trim_samples);
            duration_us = samples_to_us((uint64_t)samples_per_channel);
            if (append_converted_audio(test, &descriptors,
                    &descriptor_count, &descriptor_capacity,
                    (const uint8_t *)pcm, pcm_bytes,
                    pts_us, duration_us) != 0)
                goto done;
        }
    } else {
        goto done;
    }

    if (finish_converted_audio(test, descriptors, descriptor_count) != 0)
        goto done;
    rc = 0;

done:
    free(descriptors);
    if (rc != 0) {
        free(test->converted_audio_data);
        free(test->converted_audio_packets);
        test->converted_audio_data = NULL;
        test->converted_audio_packets = NULL;
        test->converted_audio_size = 0;
        test->converted_audio_count = 0;
        if (test->pulse_audio_active) {
            pulseaudio_backend_close();
            test->pulse_audio_active = 0;
        }
        dolby_pcm_decoder_cleanup();
        opus_eac3_transcoder_cleanup();
    }
    return rc;
}

static const ml_local_test_packet *audio_packets_for_feeder(
    local_esplus_test *test, size_t *count)
{
    if (test->converted_audio_packets) {
        *count = test->converted_audio_count;
        return test->converted_audio_packets;
    }
    *count = test->audio_count;
    return test->audio_packets;
}

static int validate_input(local_esplus_test *test,
                          const uint8_t *video_data, size_t video_size,
                          const ml_local_esplus_packet_index *video_index,
                          size_t video_count,
                          const uint8_t *audio_data, size_t audio_size,
                          const ml_local_esplus_packet_index *audio_index,
                          size_t audio_count, int audio_codec,
                          int audio_channels, int requested_output_channels,
                          int audio_sample_rate, int video_source_width,
                          int video_source_height, int surround_upmix_enabled,
                          const uint8_t *audio_codec_data,
                          size_t audio_codec_data_size,
                          ml_audio_playback_mode audio_playback_mode,
                          int dolby_passthrough_enabled,
                          ml_audio_channel_layout dolby_channel_layout)
{
    size_t i;
    int64_t origin, maximum_pts;
    ml_audio_route_request routeRequest;
    ml_audio_route_capabilities routeCapabilities;
    ml_audio_route_status routeStatus;
    if (audio_codec != 1 && audio_codec != 2) return -3;
    if (audio_channels != 6) return -4;
    if (requested_output_channels != 2 && requested_output_channels != 6 &&
        requested_output_channels != 8) return -4;
    if (audio_sample_rate != 48000) return -5;
    if (video_source_width <= 0 || video_source_height <= 0 || video_source_width > 16384 || video_source_height > 16384) return -9;
    if (surround_upmix_enabled != 0 && surround_upmix_enabled != 1) return -19;
    if (dolby_channel_layout < ML_AUDIO_LAYOUT_DEFAULT ||
        dolby_channel_layout > ML_AUDIO_LAYOUT_DISCRETE) return -5;

    memset(&routeRequest, 0, sizeof(routeRequest));
    memset(&routeCapabilities, 0, sizeof(routeCapabilities));
    routeRequest.engine = ML_AUDIO_ENGINE_ESPLUS;
    routeRequest.source = audio_codec == 1
        ? ML_AUDIO_SOURCE_EAC3_51 : ML_AUDIO_SOURCE_OPUS_51;
    routeRequest.playback_mode = audio_playback_mode;
    routeRequest.dolby_passthrough_enabled = dolby_passthrough_enabled != 0;
    routeRequest.channels = audio_channels;
    routeRequest.sample_rate = audio_sample_rate;
    routeRequest.requested_output_channels = requested_output_channels;
    routeRequest.channel_layout = dolby_channel_layout;
    routeCapabilities.opus_decoder =
        dolby_pcm_decoder_has_opus_decoder()
            ? ML_AUDIO_CAP_AVAILABLE : ML_AUDIO_CAP_UNAVAILABLE;
    routeCapabilities.ac3_decoder =
        dolby_pcm_decoder_has_ac3_decoder()
            ? ML_AUDIO_CAP_AVAILABLE : ML_AUDIO_CAP_UNAVAILABLE;
    routeCapabilities.eac3_decoder =
        dolby_pcm_decoder_has_eac3_decoder()
            ? ML_AUDIO_CAP_AVAILABLE : ML_AUDIO_CAP_UNAVAILABLE;
    routeCapabilities.eac3_encoder =
        opus_eac3_transcoder_has_eac3_encoder()
            ? ML_AUDIO_CAP_AVAILABLE : ML_AUDIO_CAP_UNAVAILABLE;
    /* ESPlus codec registration and PulseAudio are checked on the worker. */
    routeStatus = ml_audio_resolve_route(&routeRequest, &routeCapabilities,
                                         &test->audio_route);
    if (routeStatus != ML_AUDIO_ROUTE_OK) return -15;
    if (test->audio_route.output_format == ML_AUDIO_OUTPUT_NONE) return -16;
    if (test->audio_route.output_format != ML_AUDIO_OUTPUT_OPUS &&
        test->audio_route.output_format != ML_AUDIO_OUTPUT_AC3 &&
        test->audio_route.output_format != ML_AUDIO_OUTPUT_EAC3 &&
        test->audio_route.output_format != ML_AUDIO_OUTPUT_PCM_S16 &&
        test->audio_route.output_format != ML_AUDIO_OUTPUT_PULSEAUDIO)
        return -17;
    if (audio_codec == 2 &&
        (audio_codec_data_size > UINT32_MAX ||
         !validate_opus_head(audio_codec_data, audio_codec_data_size,
                             audio_channels))) return -6;
    test->opus_pre_skip_samples = audio_codec == 2
        ? (uint16_t)((uint16_t)audio_codec_data[10] |
                     ((uint16_t)audio_codec_data[11] << 8))
        : 0;

    if (copy_indexed_stream(video_data, video_size, video_index,
                            video_count, ML_LOCAL_TEST_VIDEO,
                            &test->video_data, &test->video_packets) != 0)
        return -7;
    test->video_size = video_size;
    test->video_count = video_count;
    if (copy_indexed_stream(audio_data, audio_size, audio_index,
                            audio_count, ML_LOCAL_TEST_AUDIO,
                            &test->audio_data, &test->audio_packets) != 0)
        return -8;
    test->audio_size = audio_size;
    test->audio_count = audio_count;

    if (test->video_packets[0].duration_us <= 0) return -9;
    test->video.width = video_source_width;
    test->video.height = video_source_height;
    test->video.fps = (int)((1000000ll + test->video_packets[0].duration_us / 2) /
                            test->video_packets[0].duration_us);
    if (test->video.fps <= 0) return -9;

    origin = test->video_packets[0].pts_us;
    maximum_pts = origin;
    for (i = 0; i < test->video_count; ++i) {
        if (test->video_packets[i].pts_us < origin)
            origin = test->video_packets[i].pts_us;
        if (test->video_packets[i].pts_us > maximum_pts)
            maximum_pts = test->video_packets[i].pts_us;
    }
    for (i = 0; i < test->audio_count; ++i) {
        if (test->audio_packets[i].pts_us < origin)
            origin = test->audio_packets[i].pts_us;
        if (test->audio_packets[i].pts_us > maximum_pts)
            maximum_pts = test->audio_packets[i].pts_us;
    }
    if (origin < 0 && maximum_pts > INT64_MAX + origin) return -13;
    test->timestamp_origin_us = origin;

    if (audio_codec == 2) {
        test->audio_codec_data = (uint8_t *)malloc(audio_codec_data_size);
        if (!test->audio_codec_data) return -10;
        memcpy(test->audio_codec_data, audio_codec_data, audio_codec_data_size);
        test->audio_codec_data_size = audio_codec_data_size;
    }
    test->audio_codec = audio_codec;
    test->audio_channels = audio_channels;
    test->requested_output_channels = requested_output_channels;
    test->upmix_enabled = surround_upmix_enabled;
    test->audio_sample_rate = audio_sample_rate;
    return 0;
}

int ml_local_esplus_test_start(
    const uint8_t *video_data, size_t video_size,
    const ml_local_esplus_packet_index *video_index, size_t video_count,
    const uint8_t *audio_data, size_t audio_size,
    const ml_local_esplus_packet_index *audio_index, size_t audio_count,
    int audio_codec, int audio_channels, int requested_output_channels,
    int audio_sample_rate, int video_source_width, int video_source_height,
    int surround_upmix_enabled,
    const uint8_t *audio_codec_data, size_t audio_codec_data_size,
    ml_audio_playback_mode audio_playback_mode,
    int dolby_passthrough_enabled, ml_audio_channel_layout dolby_channel_layout,
    int legacy_mode_enabled, int game_mode_enabled,
    int audio_sync_enabled, int video_sync_enabled, int video_window_priority_enabled,
    int video_x, int video_y, int video_width, int video_height,
    int viewport_width, int viewport_height)
{
    int rc;
    if (video_x < 0 || video_y < 0 || video_width != 640 ||
        video_height != 360 || viewport_width <= 0 || viewport_height <= 0 ||
        (int64_t)video_x + video_width > viewport_width ||
        (int64_t)video_y + video_height > viewport_height)
        return -18;

    pthread_mutex_lock(&g_test.control_mutex);
    if (g_test.worker_started) {
        if (!atomic_load_explicit(&g_test.worker_finished, memory_order_acquire)) {
            pthread_mutex_unlock(&g_test.control_mutex);
            return -1;
        }
        pthread_join(g_test.worker, NULL);
        g_test.worker_started = 0;
    }

    pthread_mutex_lock(&g_test.state_mutex);
    g_test.error[0] = '\0';
    g_test.ready_audio = 0;
    g_test.ready_video = 0;
    g_test.prepare_done = 0;
    g_test.prepare_success = 0;
    g_test.started = 0;
    g_test.prepared = 0;
    g_test.pending_audio_count = 0;
    g_test.bound = 0;
    g_test.player = NULL;
    g_test.video_submitted = 0;
    g_test.video_x = video_x;
    g_test.video_y = video_y;
    g_test.video_width = video_width;
    g_test.video_height = video_height;
    g_test.viewport_width = viewport_width;
    g_test.viewport_height = viewport_height;
    g_test.legacy_mode_enabled = legacy_mode_enabled != 0;
    g_test.game_mode_enabled = game_mode_enabled != 0;
    g_test.audio_sync_enabled = audio_sync_enabled != 0;
    g_test.video_sync_enabled = video_sync_enabled != 0;
    g_test.video_window_priority_enabled = video_window_priority_enabled != 0;
    pthread_mutex_unlock(&g_test.state_mutex);
    atomic_store_explicit(&g_test.error_code, 0, memory_order_release);
    {
        unsigned generation = atomic_fetch_add_explicit(
            &g_test.generation, 1, memory_order_acq_rel) + 1;
        if (generation == 0)
            (void)atomic_fetch_add_explicit(&g_test.generation, 1, memory_order_acq_rel);
    }
    atomic_store_explicit(&g_test.stop_requested, 0, memory_order_release);
    atomic_store_explicit(&g_test.worker_finished, 0, memory_order_release);
    atomic_store_explicit(&g_test.state, LOCAL_ESPLUS_STARTING, memory_order_release);

    rc = validate_input(&g_test, video_data, video_size, video_index, video_count,
                        audio_data, audio_size, audio_index, audio_count,
                        audio_codec, audio_channels, requested_output_channels,
                        audio_sample_rate, video_source_width, video_source_height,
                        surround_upmix_enabled,
                        audio_codec_data, audio_codec_data_size,
                        audio_playback_mode, dolby_passthrough_enabled,
                        dolby_channel_layout);
    if (rc != 0) {
        set_error(&g_test, "invalid_local_test_input", rc);
        cleanup_payloads(&g_test);
        atomic_store_explicit(&g_test.state, LOCAL_ESPLUS_FAILED, memory_order_release);
        atomic_store_explicit(&g_test.worker_finished, 1, memory_order_release);
        pthread_mutex_unlock(&g_test.control_mutex);
        return rc;
    }

    if (pthread_create(&g_test.worker, NULL, worker_main, &g_test) != 0) {
        set_error(&g_test, "local_worker_create_failed", -11);
        cleanup_payloads(&g_test);
        atomic_store_explicit(&g_test.state, LOCAL_ESPLUS_FAILED, memory_order_release);
        atomic_store_explicit(&g_test.worker_finished, 1, memory_order_release);
        pthread_mutex_unlock(&g_test.control_mutex);
        return -11;
    }
    g_test.worker_started = 1;
    pthread_mutex_unlock(&g_test.control_mutex);
    return 0;
}

void ml_local_esplus_test_stop(void)
{
    int state;
    pthread_mutex_lock(&g_test.control_mutex);
    state = atomic_load_explicit(&g_test.state, memory_order_acquire);
    if (state == LOCAL_ESPLUS_STARTING || state == LOCAL_ESPLUS_RUNNING ||
        state == LOCAL_ESPLUS_STOPPING) {
        atomic_store_explicit(&g_test.state, LOCAL_ESPLUS_STOPPING, memory_order_release);
        atomic_store_explicit(&g_test.stop_requested, 1, memory_order_release);
        pthread_mutex_lock(&g_test.feeder_mutex);
        if (__atomic_load_n(&g_test.feeder_initialized, __ATOMIC_ACQUIRE))
            (void)ml_local_test_feeder_stop(&g_test.feeder);
        pthread_mutex_unlock(&g_test.feeder_mutex);
        pthread_mutex_lock(&g_test.state_mutex);
        pthread_cond_broadcast(&g_test.state_changed);
        pthread_mutex_unlock(&g_test.state_mutex);
    }
    /*
     * Do not join an active worker from the command thread. The worker may be
     * waiting for ecore_main_loop_thread_safe_call_sync() to run on this same
     * thread while it destroys its native Wayland window. Joining here would
     * prevent that callback from running and deadlock Stop.
     *
     * The status path reaps the thread after worker_finished is published.
     */
    pthread_mutex_unlock(&g_test.control_mutex);
}

int ml_local_esplus_test_state(void)
{
    int state;
    pthread_mutex_lock(&g_test.control_mutex);
    if (g_test.worker_started &&
        atomic_load_explicit(&g_test.worker_finished, memory_order_acquire)) {
        pthread_join(g_test.worker, NULL);
        g_test.worker_started = 0;
    }
    state = atomic_load_explicit(&g_test.state, memory_order_acquire);
    /*
     * worker_main publishes its terminal state just before worker_finished.
     * Do not let the caller release the WMP lifecycle during that final
     * return window; report STOPPING until the thread can be joined.
     */
    if (g_test.worker_started &&
        (state == LOCAL_ESPLUS_FINISHED || state == LOCAL_ESPLUS_FAILED))
        state = LOCAL_ESPLUS_STOPPING;
    pthread_mutex_unlock(&g_test.control_mutex);
    return state;
}

size_t ml_local_esplus_test_get_error(char *buffer, size_t capacity)
{
    size_t length;
    pthread_mutex_lock(&g_test.state_mutex);
    length = strlen(g_test.error);
    if (buffer && capacity > 0) {
        size_t copied = length < capacity - 1 ? length : capacity - 1;
        if (copied) memcpy(buffer, g_test.error, copied);
        buffer[copied] = '\0';
    }
    pthread_mutex_unlock(&g_test.state_mutex);
    return length;
}
