/*
 * Full production worker harness. The real local_test_esplus.c worker, H.264
 * parser and A/V feeder run unchanged; only the firmware adapter and Wayland
 * Ecore entry points are replaced by deterministic mocks.
 */
#include "../engine/mlclient/local_test_esplus.c"
#include "fixture_index.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static wmp_esplus_callbacks_t mock_callbacks;
static void *mock_callback_context;
static atomic_int mock_open_count = ATOMIC_VAR_INIT(0);
static atomic_int mock_prepare_count = ATOMIC_VAR_INIT(0);
static atomic_int mock_start_count = ATOMIC_VAR_INIT(0);
static atomic_int mock_submit_count = ATOMIC_VAR_INIT(0);
static atomic_int mock_video_info_count = ATOMIC_VAR_INIT(0);
static atomic_int mock_audio_info_count = ATOMIC_VAR_INIT(0);
static atomic_int mock_stop_count = ATOMIC_VAR_INIT(0);
static atomic_int mock_close_count = ATOMIC_VAR_INIT(0);
static atomic_int mock_destroy_count = ATOMIC_VAR_INIT(0);
static int mock_expected_audio_codec;
extern int fake_upmix_enabled;
static uint64_t mock_first_audio_pts_ns;
static uint64_t mock_first_audio_duration_ns;
static uint8_t mock_audio_codec_data[64];
static size_t mock_audio_codec_data_size;
static int mock_audio_submit_seen;
static int mock_dst_roi_selected;
static int mock_display_roi_count;

static wmp_esplus_call_result_t call_ok(void)
{
    wmp_esplus_call_result_t r = { WMP_ESPLUS_CALL_SUCCESS, 1 };
    return r;
}

static wmp_esplus_submit_result_t submit_ok(void)
{
    wmp_esplus_submit_result_t r = { WMP_ESPLUS_SUBMIT_SUCCESS, 4 };
    return r;
}

wmp_esplus_probe_result_e wmp_esplus_probe(
    wmp_esplus_api_t *api, char *report, size_t capacity)
{
    memset(api, 0, sizeof(*api));
    api->library = (void *)(uintptr_t)1;
    api->destroy = (void *)(uintptr_t)1;
    api->selected_family = WMP_ESPLUS_FAMILY_ADD;
    if (report && capacity) snprintf(report, capacity, "mock ADD firmware");
    return WMP_ESPLUS_PROBE_OK;
}

void wmp_esplus_close(wmp_esplus_api_t *api) { (void)api; }

void *wmp_esplus_adapter_create(wmp_esplus_api_t *api)
{
    (void)api;
    return (void *)(uintptr_t)2;
}

int wmp_esplus_adapter_bind(
    wmp_esplus_adapter_t *adapter, wmp_esplus_api_t *api, void *player,
    const wmp_esplus_callbacks_t *callbacks, void *context)
{
    memset(adapter, 0, sizeof(*adapter));
    adapter->api = api;
    adapter->player = player;
    adapter->callbacks = *callbacks;
    adapter->context = context;
    adapter->callbacks_registered = 1;
    mock_callbacks = *callbacks;
    mock_callback_context = context;
    if (mock_callbacks.ready_to_prepare) {
        mock_callbacks.ready_to_prepare(WMP_ESPLUS_STREAM_AUDIO, context);
        mock_callbacks.ready_to_prepare(WMP_ESPLUS_STREAM_VIDEO, context);
    }
    return 0;
}

void wmp_esplus_adapter_unbind(wmp_esplus_adapter_t *adapter)
{
    (void)adapter;
    memset(&mock_callbacks, 0, sizeof(mock_callbacks));
    mock_callback_context = NULL;
}

wmp_esplus_call_result_t wmp_esplus_adapter_open(wmp_esplus_adapter_t *a)
{
    (void)a;
    atomic_fetch_add(&mock_open_count, 1);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_close(wmp_esplus_adapter_t *a)
{
    (void)a;
    atomic_fetch_add(&mock_close_count, 1);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_destroy(wmp_esplus_adapter_t *a)
{
    (void)a;
    atomic_fetch_add(&mock_destroy_count, 1);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_prepare_async(wmp_esplus_adapter_t *a)
{
    (void)a;
    atomic_fetch_add(&mock_prepare_count, 1);
    if (mock_callbacks.prepare_async_done)
        mock_callbacks.prepare_async_done(true, mock_callback_context);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_start(wmp_esplus_adapter_t *a)
{
    (void)a;
    atomic_fetch_add(&mock_start_count, 1);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_stop(wmp_esplus_adapter_t *a)
{
    (void)a;
    atomic_fetch_add(&mock_stop_count, 1);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_set_ecore_display(
    wmp_esplus_adapter_t *a, int type, void *display,
    int x, int y, int width, int height)
{
    (void)a; (void)type; (void)display;
    /* Ecore surface coordinates are local; DST_ROI owns screen placement. */
    assert(x == 0 && y == 0 && width == 640 && height == 360);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_set_display_mode(
    wmp_esplus_adapter_t *a, int mode)
{
    (void)a;
    assert(mode == 5);
    mock_dst_roi_selected = 1;
    return call_ok();
}

int wmp_esplus_adapter_has_display_roi(const wmp_esplus_adapter_t *a)
{
    (void)a;
    return 1;
}

wmp_esplus_call_result_t wmp_esplus_adapter_set_display_roi(
    wmp_esplus_adapter_t *a, int x, int y, int width, int height)
{
    (void)a;
    assert(mock_dst_roi_selected && "ROI must be configured after DST_ROI");
    assert(x == 640 && y == 360 && width == 640 && height == 360);
    ++mock_display_roi_count;
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_set_video_info(
    wmp_esplus_adapter_t *a, const wmp_esplus_video_info_t *info)
{
    (void)a;
    assert(info && info->width > 0 && info->height > 0);
    atomic_fetch_add(&mock_video_info_count, 1);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_set_audio_info(
    wmp_esplus_adapter_t *a, const wmp_esplus_audio_info_t *info)
{
    (void)a;
    assert(info && info->channels == 6 && info->sample_rate == 48000);
    if (mock_expected_audio_codec == 2) {
        const uint8_t *opus_head = (const uint8_t *)info->codec_data;
        assert(info->mime_type == WMP_ESPLUS_AUDIO_MIME_OPUS);
        assert(opus_head && info->codec_data_size >= 19);
        assert(memcmp(opus_head, "OpusHead", 8) == 0);
        assert(opus_head[9] == 6);
        assert(opus_head[18] == 1);
        assert(info->codec_data_size <= sizeof(mock_audio_codec_data));
        memcpy(mock_audio_codec_data, info->codec_data, info->codec_data_size);
        mock_audio_codec_data_size = info->codec_data_size;
    } else {
        assert(info->mime_type == WMP_ESPLUS_AUDIO_MIME_EAC3);
        assert(info->codec_data == NULL || info->codec_data_size == 0);
    }
    atomic_fetch_add(&mock_audio_info_count, 1);
    return call_ok();
}

wmp_esplus_call_result_t wmp_esplus_adapter_set_low_latency_mode(
    wmp_esplus_adapter_t *a, int mode, int *raw)
{
    (void)a; (void)mode;
    if (raw) *raw = 1;
    return call_ok();
}

wmp_esplus_submit_result_t wmp_esplus_adapter_submit(
    wmp_esplus_adapter_t *a, const wmp_esplus_packet_t *packet)
{
    (void)a;
    assert(packet && packet->data && packet->size > 0);
    assert(packet->type == WMP_ESPLUS_STREAM_AUDIO ||
           packet->type == WMP_ESPLUS_STREAM_VIDEO);
    if (packet->type == WMP_ESPLUS_STREAM_AUDIO && !mock_audio_submit_seen) {
        mock_first_audio_pts_ns = packet->pts_ns;
        mock_first_audio_duration_ns = packet->duration_ns;
        mock_audio_submit_seen = 1;
    }
    atomic_fetch_add(&mock_submit_count, 1);
    return submit_ok();
}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    long length;
    uint8_t *data;
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) <= 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    data = (uint8_t *)malloc((size_t)length);
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *size = (size_t)length;
    return data;
}

static void wait_ms(unsigned ms)
{
    struct timespec delay;
    delay.tv_sec = (time_t)(ms / 1000u);
    delay.tv_nsec = (long)(ms % 1000u) * 1000000l;
    nanosleep(&delay, NULL);
}

static atomic_int stop_returned = ATOMIC_VAR_INIT(0);

static void *request_stop(void *opaque)
{
    (void)opaque;
    ml_local_esplus_test_stop();
    atomic_store_explicit(&stop_returned, 1, memory_order_release);
    return NULL;
}

int main(int argc, char **argv)
{
    char path[1024];
    uint8_t *video, *audio;
    size_t video_size = 0, audio_size = 0;
    unsigned waited = 0;
    char error[192] = {0};
    int state;

    int audio_codec;
    const uint8_t *codec_data = NULL;
    size_t codec_data_size = 0;
    assert(argc == 3);
    audio_codec = strcmp(argv[2], "opus") == 0 ? 2 : 1;
    assert(strcmp(argv[2], "eac3") == 0 || strcmp(argv[2], "opus") == 0);
    mock_expected_audio_codec = audio_codec;
    if (audio_codec == 2) {
        codec_data = fixture_opus_head;
        codec_data_size = fixture_opus_head_size;
    }
    snprintf(path, sizeof(path), "%s/res/LFE-SBR-video.h264", argv[1]);
    video = read_file(path, &video_size);
    assert(video != NULL);
    snprintf(path, sizeof(path), "%s/res/LFE-SBR-audio.%s", argv[1],
             audio_codec == 2 ? "opus" : "eac3");
    audio = read_file(path, &audio_size);
    assert(audio != NULL);

    assert(ml_local_esplus_test_start(
        video, video_size, fixture_video_index, fixture_video_count,
        audio, audio_size,
        audio_codec == 2 ? fixture_opus_index : fixture_audio_index,
        audio_codec == 2 ? fixture_opus_count : fixture_audio_count,
        audio_codec, 6, 6, 48000, 1, codec_data, codec_data_size,
        ML_AUDIO_MODE_WMP_DIRECT, 0, ML_AUDIO_LAYOUT_DEFAULT,
        0, 0, 1, 1,
        640, 360, 640, 360, 1920, 1080) == 0);
    assert(g_test.upmix_enabled == 1,
           "the local-test worker must use the cached upmix flag supplied by JavaScript");

    while ((state = ml_local_esplus_test_state()) == LOCAL_ESPLUS_STARTING &&
           waited < 10000) {
        wait_ms(10);
        waited += 10;
    }
    if (state != LOCAL_ESPLUS_RUNNING && state != LOCAL_ESPLUS_FINISHED) {
        (void)ml_local_esplus_test_get_error(error, sizeof(error));
        fprintf(stderr, "ESPlus startup failed: state=%d error=%s\\n", state, error);
    }
    assert(state == LOCAL_ESPLUS_RUNNING || state == LOCAL_ESPLUS_FINISHED);
    if (state == LOCAL_ESPLUS_RUNNING) {
        void (*block_next_sync)(void);
        int (*wait_for_sync)(unsigned);
        void (*release_sync)(void);
        pthread_t stopper;

        wait_ms(300);
        assert(__atomic_load_n(&g_test.video_submitted, __ATOMIC_ACQUIRE));
        *(void **)(&block_next_sync) = dlsym(
            g_test.ecore.ecore_lib, "fake_ecore_block_next_sync");
        *(void **)(&wait_for_sync) = dlsym(
            g_test.ecore.ecore_lib, "fake_ecore_wait_for_sync");
        *(void **)(&release_sync) = dlsym(
            g_test.ecore.ecore_lib, "fake_ecore_release_sync");
        assert(block_next_sync && wait_for_sync && release_sync);

        /*
         * Hold the worker inside the synchronous Ecore teardown call. Stop
         * must return without joining that worker, otherwise the command
         * thread and the Ecore callback deadlock each other.
         */
        block_next_sync();
        assert(pthread_create(&stopper, NULL, request_stop, NULL) == 0);
        assert(wait_for_sync(2000) == 1);
        assert(atomic_load_explicit(&stop_returned, memory_order_acquire) == 1);
        assert(ml_local_esplus_test_state() == LOCAL_ESPLUS_STOPPING);
        release_sync();
        pthread_join(stopper, NULL);
    }

    waited = 0;
    while ((state = ml_local_esplus_test_state()) != LOCAL_ESPLUS_FINISHED &&
           waited < 5000) {
        wait_ms(10);
        waited += 10;
    }
    assert(state == LOCAL_ESPLUS_FINISHED);
    assert(atomic_load(&mock_open_count) == 1);
    assert(atomic_load(&mock_video_info_count) == 1);
    assert(atomic_load(&mock_audio_info_count) == 1);
    assert(mock_first_audio_pts_ns == 0);
    assert(mock_first_audio_duration_ns ==
           (uint64_t)(audio_codec == 2 ? fixture_opus_index[0].duration_us :
                      fixture_audio_index[0].duration_us) * 1000ull);
    if (audio_codec == 2) {
        assert(mock_audio_codec_data_size == codec_data_size);
        assert(memcmp(mock_audio_codec_data, codec_data, codec_data_size) == 0);
        assert(((unsigned)mock_audio_codec_data[10] |
                ((unsigned)mock_audio_codec_data[11] << 8)) == 120u);
    }
    assert(mock_first_audio_duration_ns > 0);
    assert(atomic_load(&mock_prepare_count) == 1);
    assert(atomic_load(&mock_start_count) >= 1);
    assert(mock_display_roi_count == 1);
    assert(atomic_load(&mock_submit_count) >= 4);
    assert(atomic_load(&mock_stop_count) == 1);
    assert(atomic_load(&mock_close_count) == 1);
    assert(atomic_load(&mock_destroy_count) == 1);
    assert(ml_local_esplus_test_get_error(error, sizeof(error)) == 0);

    free(video);
    free(audio);
    puts("ESPlus production worker integration harness passed.");
    return 0;
}
