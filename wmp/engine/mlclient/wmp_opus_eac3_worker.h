#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int wmp_opus_eac3_worker_start(const void* opus_configuration,
                               int output_channels,
                               uint32_t input_max_age_us);
int wmp_opus_eac3_worker_submit(const uint8_t* data, int size,
                                int collect_stats, uint64_t generation);
void wmp_opus_eac3_worker_stop(void);
int wmp_opus_eac3_worker_buffer_utilization_percent(void);
int wmp_opus_eac3_worker_set_upmix_enabled(int enabled);
int wmp_opus_eac3_worker_set_upmix_request_id(uint64_t request_id);
int wmp_opus_eac3_worker_get_upmix_failure_diagnostic(
    int* failure_code, int* failure_stage, int* failure_av_error);
uint32_t wmp_opus_eac3_worker_average_latency_us(void);

/* Implemented by audio_opus.c; delivery copies the bytes into its own FIFO. */
int wmp_audio_submit_transcoded_packet(const uint8_t* data, uint32_t size,
                                       uint64_t duration_ns, uint64_t generation);
void wmp_audio_transcode_upmix_complete(uint64_t request_id, int success);
void wmp_audio_transcode_failed(void);

#ifdef __cplusplus
}
#endif
