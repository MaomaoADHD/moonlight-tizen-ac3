#ifndef MOONLIGHT_LOCAL_TEST_ESPLUS_H
#define MOONLIGHT_LOCAL_TEST_ESPLUS_H

#include <stddef.h>
#include <stdint.h>
#include "../../../common/audio_route_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t offset;
    uint32_t size;
    int64_t pts_us;
    int64_t dts_us;
    int64_t duration_us;
    int keyframe;
    /* Packet side data, preserved for software conversion paths. */
    uint32_t skip_samples;
    uint32_t discard_padding_samples;
} ml_local_esplus_packet_index;

/*
 * Start an isolated ESPlus local A/V test. Packet indexes describe contiguous
 * elementary-stream payloads in decode order (video) and presentation order
 * (audio). The implementation copies all supplied data before returning.
 *
 * audio_codec: 1 = AC-3, 2 = Opus.
 * audio_playback_mode: saved playback mode resolved by audio_route_policy.
 * The shared resolver selects the output route. This worker supports compressed
 * OPUS/AC-3, Opus/AC-3->PCM, Opus->E-AC-3 and Opus/AC-3->PulseAudio.
 * Unsupported combinations fail closed; no route is silently changed to DIRECT.
 * For Opus, codec_data must contain the OpusHead configuration for this track.
 */
/* Negative start results:
 * -1 busy; -3 unsupported audio codec; -4 fixture must be 5.1;
 * -5 sample rate must be 48 kHz; -6 invalid OpusHead;
 * -7 invalid video packet index; -8 invalid audio packet index;
 * -9 invalid video dimensions from JSON metadata; -10 allocation failure;
 * -11 worker creation failure; -13 PTS range cannot be represented by the
 * ESPlus timestamp API; -15 the shared route resolver rejected the request;
 * -16 audio output is disabled; -17 the resolved route needs a converter not
 * yet attached to the local-test worker; -18 invalid local display rectangle;
 * -19 invalid surround-upmix flag. No route is silently substituted.
 */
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
    int viewport_width, int viewport_height);

/*
 * Request asynchronous stop. This function never waits for the worker;
 * poll ml_local_esplus_test_state() until it reaches a terminal state.
 */
void ml_local_esplus_test_stop(void);

/*
 * 0=idle, 1=starting, 2=running (first video packet accepted),
 * 3=stopping, 4=finished, 5=failed.
 * Reaps the worker thread after its teardown has completed.
 */
int ml_local_esplus_test_state(void);
size_t ml_local_esplus_test_get_error(char *buffer, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
