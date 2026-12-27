/*
 * White-box harness for the production ESPlus local-test callbacks, packet
 * hand-off and teardown. Including the implementation keeps its static
 * lifecycle functions under test; external firmware calls are deterministic
 * mocks and no Samsung player or display is required.
 */
#include "../engine/mlclient/local_test_esplus.c"

#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

extern void fake_audio_reset(void);
extern int fake_pcm_opus_init_calls;
extern int fake_pcm_pulse_init_calls;
extern int fake_pcm_process_calls;
extern int fake_eac3_init_calls;
extern int fake_eac3_process_calls;
extern int fake_output_channels;
extern int fake_pulseaudio_open_calls;
extern int fake_pulseaudio_write_calls;
extern uint16_t fake_preskip_samples;

static int mock_display_call_order[3];
static int mock_display_call_count;
static int mock_display_roi_x, mock_display_roi_y;
static int mock_display_roi_width, mock_display_roi_height;
static int mock_display_surface_x, mock_display_surface_y;
static int mock_display_surface_width, mock_display_surface_height;
static int mock_display_mode;
static wmp_esplus_call_result_t mock_display_roi_result = {
    WMP_ESPLUS_CALL_SUCCESS, 0
};
static int mock_start_calls;
static int mock_submit_calls;
static int mock_submit_sequence[8];
static uint64_t mock_pts[8];
static uint64_t mock_duration[8];
static wmp_esplus_submit_status_e mock_submit_status = WMP_ESPLUS_SUBMIT_SUCCESS;
static atomic_int mock_teardown_done = ATOMIC_VAR_INIT(0);

wmp_esplus_call_result_t wmp_esplus_adapter_start(wmp_esplus_adapter_t *adapter)
{
    wmp_esplus_call_result_t r = { WMP_ESPLUS_CALL_SUCCESS, 1 };
    (void)adapter;
    ++mock_start_calls;
    return r;
}

wmp_esplus_submit_result_t wmp_esplus_adapter_submit(
    wmp_esplus_adapter_t *adapter, const wmp_esplus_packet_t *packet)
{
    wmp_esplus_submit_result_t r;
    (void)adapter;
    assert(packet != NULL);
    if (mock_submit_status == WMP_ESPLUS_SUBMIT_SUCCESS) {
        assert(mock_submit_calls < 8);
        mock_submit_sequence[mock_submit_calls] = packet->type;
        mock_pts[mock_submit_calls] = packet->pts_ns;
        mock_duration[mock_submit_calls] = packet->duration_ns;
        ++mock_submit_calls;
    }
    r.status = mock_submit_status;
    r.raw_status = mock_submit_status == WMP_ESPLUS_SUBMIT_SUCCESS ? 4 : 3;
    return r;
}

wmp_esplus_call_result_t wmp_esplus_adapter_set_ecore_display(
    wmp_esplus_adapter_t *a, int display_type, void *display,
    int x, int y, int width, int height)
{
    wmp_esplus_call_result_t r = { WMP_ESPLUS_CALL_SUCCESS, 0 };
    (void)a;
    assert(display_type == 1 && display != NULL);
    mock_display_call_order[mock_display_call_count++] = 1;
    mock_display_surface_x = x; mock_display_surface_y = y;
    mock_display_surface_width = width; mock_display_surface_height = height;
    return r;
}
wmp_esplus_call_result_t wmp_esplus_adapter_set_display_roi(
    wmp_esplus_adapter_t *a, int x, int y, int width, int height)
{
    (void)a;
    mock_display_call_order[mock_display_call_count++] = 2;
    mock_display_roi_x = x; mock_display_roi_y = y;
    mock_display_roi_width = width; mock_display_roi_height = height;
    return mock_display_roi_result;
}
wmp_esplus_call_result_t wmp_esplus_adapter_set_display_mode(
    wmp_esplus_adapter_t *a, int mode)
{
    wmp_esplus_call_result_t r = { WMP_ESPLUS_CALL_SUCCESS, 0 };
    (void)a;
    mock_display_call_order[mock_display_call_count++] = 3;
    mock_display_mode = mode;
    return r;
}
wmp_esplus_call_result_t wmp_esplus_adapter_stop(wmp_esplus_adapter_t *a)
{ wmp_esplus_call_result_t r = { WMP_ESPLUS_CALL_SUCCESS, 1 }; (void)a; return r; }
wmp_esplus_call_result_t wmp_esplus_adapter_close(wmp_esplus_adapter_t *a)
{ wmp_esplus_call_result_t r = { WMP_ESPLUS_CALL_SUCCESS, 1 }; (void)a; return r; }
wmp_esplus_call_result_t wmp_esplus_adapter_destroy(wmp_esplus_adapter_t *a)
{ wmp_esplus_call_result_t r = { WMP_ESPLUS_CALL_SUCCESS, 1 }; (void)a; return r; }
void wmp_esplus_adapter_unbind(wmp_esplus_adapter_t *a) { (void)a; }
void wmp_esplus_close(wmp_esplus_api_t *a) { (void)a; }

int ml_local_test_feeder_stop(ml_local_test_feeder *f) { (void)f; return 0; }
int ml_local_test_feeder_join(ml_local_test_feeder *f) { (void)f; return 0; }
void ml_local_test_feeder_destroy(ml_local_test_feeder *f) { (void)f; }

static void reset_test_state(void)
{
    memset(&g_test.adapter, 0, sizeof(g_test.adapter));
    memset(&g_test.api, 0, sizeof(g_test.api));
    memset(&g_test.ecore, 0, sizeof(g_test.ecore));
    g_test.player = NULL;
    g_test.bound = 0;
    g_test.ready_audio = 0;
    g_test.ready_video = 0;
    g_test.prepare_done = 0;
    g_test.prepare_success = 0;
    g_test.prepared = 1;
    g_test.started = 0;
    g_test.pending_audio_count = 0;
    g_test.timestamp_origin_us = 100;
    g_test.video_submitted = 0;
    g_test.error[0] = '\0';
    atomic_store(&g_test.error_code, 0);
    atomic_store(&g_test.stop_requested, 0);
    atomic_store(&g_test.callbacks_inflight, 0);
    atomic_store(&g_test.generation, 42);
    mock_start_calls = 0;
    mock_submit_calls = 0;
    memset(mock_submit_sequence, 0, sizeof(mock_submit_sequence));
    memset(mock_pts, 0, sizeof(mock_pts));
    memset(mock_duration, 0, sizeof(mock_duration));
    mock_submit_status = WMP_ESPLUS_SUBMIT_SUCCESS;
}

static void initialize_opus_test_input(local_esplus_test *test,
                                         ml_local_test_packet *packet,
                                         uint8_t *head)
{
    static const uint8_t opus_packet[] = {0x7f, 0xe0, 0x01};
    memset(test, 0, sizeof(*test));
    memset(head, 0, 27);
    memcpy(head, "OpusHead", 8);
    head[8] = 1;
    head[9] = 6;
    head[10] = 120;
    head[11] = 0;
    head[12] = 0x80;
    head[13] = 0xbb;
    head[18] = 1;
    head[19] = 4;
    head[20] = 2;
    head[21] = 0;
    head[22] = 4;
    head[23] = 1;
    head[24] = 2;
    head[25] = 3;
    head[26] = 5;

    packet->stream = ML_LOCAL_TEST_AUDIO;
    packet->data = opus_packet;
    packet->size = sizeof(opus_packet);
    packet->pts_us = -3000;
    packet->dts_us = -3000;
    packet->duration_us = 5000;
    packet->keyframe = 0;
    packet->skip_samples = 0;
    packet->discard_padding_samples = 0;

    test->audio_codec = 2;
    test->audio_channels = 6;
    test->requested_output_channels = 6;
    test->audio_sample_rate = 48000;
    test->audio_codec_data = head;
    test->audio_codec_data_size = 27;
    test->opus_pre_skip_samples = 120;
    test->audio_packets = packet;
    test->audio_count = 1;
    test->audio_route.output_channels = 6;
    test->audio_route.output_sample_rate = 48000;
    test->upmix_enabled = 0;
    atomic_init(&test->stop_requested, 0);
}

static void test_opus_pcm_route_uses_pre_skip_and_converted_packets(void)
{
    local_esplus_test test;
    ml_local_test_packet input;
    uint8_t head[27];
    size_t count = 0;
    const ml_local_test_packet *packets;

    initialize_opus_test_input(&test, &input, head);
    test.audio_route.output_format = ML_AUDIO_OUTPUT_PCM_S16;
    test.audio_route.processing = ML_AUDIO_PROCESS_OPUS_TO_PCM;
    fake_audio_reset();

    assert(prepare_audio_route(&test) == 0);
    assert(fake_pcm_opus_init_calls == 1);
    assert(fake_pcm_process_calls == 1);
    assert(fake_preskip_samples == 120);
    assert(fake_output_channels == 6);
    packets = audio_packets_for_feeder(&test, &count);
    assert(count == 1 && packets == test.converted_audio_packets);
    assert(packets[0].pts_us == -500);
    assert(packets[0].duration_us == 5000);
    assert(packets[0].size == 240u * 6u * sizeof(int16_t));
    free(test.converted_audio_data);
    free(test.converted_audio_packets);
}

static void test_opus_eac3_route_uses_pre_skip_and_encoder_timeline(void)
{
    local_esplus_test test;
    ml_local_test_packet input;
    uint8_t head[27];
    size_t count = 0;
    const ml_local_test_packet *packets;

    initialize_opus_test_input(&test, &input, head);
    test.audio_route.output_format = ML_AUDIO_OUTPUT_EAC3;
    test.audio_route.processing = ML_AUDIO_PROCESS_OPUS_TO_EAC3;
    fake_audio_reset();

    assert(prepare_audio_route(&test) == 0);
    assert(fake_eac3_init_calls == 1);
    assert(fake_eac3_process_calls == 1);
    assert(fake_preskip_samples == 120);
    packets = audio_packets_for_feeder(&test, &count);
    assert(count == 1 && packets == test.converted_audio_packets);
    assert(packets[0].pts_us == -500);
    assert(packets[0].duration_us == 32000);
    free(test.converted_audio_data);
    free(test.converted_audio_packets);
}

static void test_pulseaudio_route_uses_decoder_without_esplus_audio_track(void)
{
    local_esplus_test test;
    ml_local_test_packet input;
    uint8_t head[27];

    initialize_opus_test_input(&test, &input, head);
    test.audio_route.output_format = ML_AUDIO_OUTPUT_PULSEAUDIO;
    test.audio_route.processing = ML_AUDIO_PROCESS_OPUS_TO_PULSEAUDIO;
    test.audio_route.output_channels = 2;
    fake_audio_reset();

    assert(prepare_audio_route(&test) == 0);
    assert(test.pulse_audio_active == 1);
    assert(test.converted_audio_packets == NULL);
    assert(fake_pcm_pulse_init_calls == 1);
    assert(submit_audio_packet(&test, &input) == 0);
    assert(fake_pcm_process_calls == 1);
    assert(fake_pulseaudio_open_calls == 1);
    assert(fake_pulseaudio_write_calls == 1);
}

static void test_display_roi_uses_full_surface_and_explicit_destination(void)
{
    wmp_esplus_adapter_t adapter;
    int display_token = 1;
    memset(&adapter, 0, sizeof(adapter));
    mock_display_call_count = 0;
    mock_display_roi_result.status = WMP_ESPLUS_CALL_SUCCESS;
    mock_display_roi_result.raw_status = 0;

    assert(configure_video_display(&adapter, &display_token,
                                   720, 360, 480, 360) == 0);
    assert(mock_display_call_count == 3);
    assert(mock_display_call_order[0] == 1);
    assert(mock_display_call_order[1] == 2);
    assert(mock_display_call_order[2] == 3);
    assert(mock_display_surface_x == 0 && mock_display_surface_y == 0);
    assert(mock_display_surface_width == 1920 && mock_display_surface_height == 1080);
    assert(mock_display_roi_x == 720 && mock_display_roi_y == 360);
    assert(mock_display_roi_width == 480 && mock_display_roi_height == 360);
    assert(mock_display_mode == LOCAL_ESPLUS_DISPLAY_MODE_DST_ROI);
}

static void test_display_roi_missing_capability_stops_before_dst_roi(void)
{
    wmp_esplus_adapter_t adapter;
    int display_token = 1;
    memset(&adapter, 0, sizeof(adapter));
    mock_display_call_count = 0;
    mock_display_roi_result.status = WMP_ESPLUS_CALL_MISSING_FUNCTION;
    mock_display_roi_result.raw_status = INT_MIN;

    assert(configure_video_display(&adapter, &display_token,
                                   720, 360, 480, 360) == -5);
    assert(mock_display_call_count == 2);
    assert(mock_display_call_order[0] == 1);
    assert(mock_display_call_order[1] == 2);
}

static void test_video_rect_maps_to_fixed_tv_video_coordinates(void)
{
    assert(LOCAL_ESPLUS_DISPLAY_MODE_DST_ROI == 5);
    local_window_request request = {
        720, 360, 480, 360, 1920, 1080, 0
    };
    int x = -1, y = -1, width = -1, height = -1;

    assert(map_video_rect_to_display(&request, &x, &y, &width, &height) == 0);
    assert(x == 720 && y == 360 && width == 480 && height == 360);

    request.x = 480;
    request.y = 240;
    request.width = 320;
    request.height = 240;
    request.viewport_width = 1280;
    request.viewport_height = 720;
    assert(map_video_rect_to_display(&request, &x, &y, &width, &height) == 0);
    assert(x == 720 && y == 360 && width == 480 && height == 360);

    request.x = 1200;
    assert(map_video_rect_to_display(&request, &x, &y, &width, &height) != 0);
}

static void test_audio_preroll_waits_for_video_start(void)
{
    static const uint8_t audio_bytes[] = { 0x11, 0x22 };
    static const uint8_t video_bytes[] = { 0x00, 0x00, 0x01, 0x65 };
    ml_local_test_packet audio = {
        ML_LOCAL_TEST_AUDIO, audio_bytes, sizeof(audio_bytes),
        200, 200, 20000, 0, 0, 0
    };
    ml_local_test_packet video = {
        ML_LOCAL_TEST_VIDEO, video_bytes, sizeof(video_bytes),
        150, 150, 40000, 1, 0, 0
    };

    reset_test_state();
    assert(submit_packet(&g_test, &audio) == 0);
    assert(g_test.pending_audio_count == 1);
    assert(mock_start_calls == 0 && mock_submit_calls == 0);

    assert(submit_packet(&g_test, &video) == 0);
    assert(mock_start_calls == 1);
    assert(mock_submit_calls == 2);
    assert(mock_submit_sequence[0] == WMP_ESPLUS_STREAM_AUDIO);
    assert(mock_submit_sequence[1] == WMP_ESPLUS_STREAM_VIDEO);
    assert(mock_pts[0] == 100000);
    assert(mock_pts[1] == 50000);
    assert(mock_duration[0] == 20000000);
    assert(mock_duration[1] == 40000000);
    assert(g_test.started == 1 && g_test.pending_audio_count == 0);
    assert(g_test.video_submitted == 1);
}

static void test_opus_end_trim_duration_reaches_native_packet(void)
{
    static const uint8_t audio_bytes[] = { 0x7f, 0xe0 };
    ml_local_test_packet audio = {
        ML_LOCAL_TEST_AUDIO, audio_bytes, sizeof(audio_bytes),
        200, 200, 1417, 0, 0, 0
    };

    reset_test_state();
    g_test.prepared = 0;
    assert(submit_packet(&g_test, &audio) == 0);
    assert(mock_submit_calls == 1);
    assert(mock_pts[0] == 100000);
    assert(mock_duration[0] == 1417000);
}

static void test_prepare_and_error_callbacks_are_generation_scoped(void)
{
    void *context = (void *)(uintptr_t)42;
    reset_test_state();

    callback_ready(WMP_ESPLUS_STREAM_AUDIO, context);
    callback_ready(WMP_ESPLUS_STREAM_VIDEO, context);
    assert(g_test.ready_audio && g_test.ready_video);

    callback_prepared(true, context);
    assert(g_test.prepare_done && g_test.prepare_success);

    callback_ready(WMP_ESPLUS_STREAM_AUDIO, (void *)(uintptr_t)41);
    assert(g_test.ready_audio);

    callback_error(73, (void *)(uintptr_t)41);
    assert(atomic_load(&g_test.error_code) == 0);

    callback_error(73, context);
    assert(atomic_load(&g_test.error_code) == 73);
    assert(strcmp(g_test.error, "esplus_native_error") == 0);
}

static void test_late_prepare_callback_after_stop_is_ignored(void)
{
    reset_test_state();
    atomic_store(&g_test.stop_requested, 1);
    callback_prepared(true, (void *)(uintptr_t)42);
    assert(g_test.prepare_done == 0);
    assert(g_test.prepare_success == 0);
    assert(atomic_load(&g_test.callbacks_inflight) == 0);
}

static void test_conflict_callback_stops_local_test(void)
{
    reset_test_state();
    callback_conflict((void *)(uintptr_t)42);
    assert(atomic_load(&g_test.error_code) == -1);
    assert(strcmp(g_test.error, "esplus_resource_conflict") == 0);
}

static void *teardown_thread(void *unused)
{
    (void)unused;
    teardown_player(&g_test);
    atomic_store(&mock_teardown_done, 1);
    return NULL;
}

static void test_teardown_waits_for_callback_quiescence(void)
{
    pthread_t thread;
    unsigned original_generation;
    reset_test_state();
    atomic_store(&g_test.callbacks_inflight, 1);
    original_generation = atomic_load(&g_test.generation);
    atomic_store(&mock_teardown_done, 0);

    assert(pthread_create(&thread, NULL, teardown_thread, NULL) == 0);
    while (atomic_load(&g_test.generation) == original_generation) {
        struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }
    {
        struct timespec pause = { 0, 10000000 };
        nanosleep(&pause, NULL);
    }
    assert(atomic_load(&mock_teardown_done) == 0);
    callback_leave(&g_test);
    assert(pthread_join(thread, NULL) == 0);
    assert(atomic_load(&mock_teardown_done) == 1);
    assert(atomic_load(&g_test.callbacks_inflight) == 0);
}

static void test_terminal_state_waits_for_worker_exit(void)
{
    reset_test_state();
    g_test.worker_started = 1;
    atomic_store(&g_test.worker_finished, 0);
    atomic_store(&g_test.state, LOCAL_ESPLUS_FINISHED);
    assert(ml_local_esplus_test_state() == LOCAL_ESPLUS_STOPPING);
    g_test.worker_started = 0;
    atomic_store(&g_test.worker_finished, 1);
}

static void test_stop_during_startup_wakes_waiters(void)
{
    reset_test_state();
    atomic_store(&g_test.state, LOCAL_ESPLUS_STARTING);
    ml_local_esplus_test_stop();
    assert(atomic_load(&g_test.stop_requested) == 1);
    assert(atomic_load(&g_test.state) == LOCAL_ESPLUS_STOPPING);
}

int main(void)
{
    test_display_roi_uses_full_surface_and_explicit_destination();
    test_display_roi_missing_capability_stops_before_dst_roi();
    test_video_rect_maps_to_fixed_tv_video_coordinates();
    test_audio_preroll_waits_for_video_start();
    test_opus_pcm_route_uses_pre_skip_and_converted_packets();
    test_opus_eac3_route_uses_pre_skip_and_encoder_timeline();
    test_pulseaudio_route_uses_decoder_without_esplus_audio_track();
    test_opus_end_trim_duration_reaches_native_packet();
    test_prepare_and_error_callbacks_are_generation_scoped();
    test_late_prepare_callback_after_stop_is_ignored();
    test_conflict_callback_stops_local_test();
    test_teardown_waits_for_callback_quiescence();
    test_terminal_state_waits_for_worker_exit();
    test_stop_during_startup_wakes_waiters();
    puts("ESPlus production-core lifecycle harness passed.");
    return 0;
}
