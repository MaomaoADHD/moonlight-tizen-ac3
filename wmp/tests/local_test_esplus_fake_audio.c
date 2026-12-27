#include "dolby_pcm_decoder.h"
#include "opus_eac3_transcoder.h"
#include "mlengine.h"
#include "engine_pulseaudio.h"

#include <string.h>

int fake_pcm_init_calls;
int fake_pcm_opus_init_calls;
int fake_pcm_pulse_init_calls;
int fake_pcm_process_calls;
int fake_eac3_init_calls;
int fake_eac3_process_calls;
int fake_upmix_enabled;
uint16_t fake_preskip_samples;
int fake_output_channels;
int fake_pulseaudio_open_calls;
int fake_pulseaudio_write_calls;
int fake_pulseaudio_close_calls;

static int16_t fake_pcm[240 * 8];
static const uint8_t fake_eac3_packet[] = {0x0b, 0x77, 0x00, 0x00, 0x00, 0x00};

void fake_audio_reset(void)
{
    fake_pcm_init_calls = 0;
    fake_pcm_opus_init_calls = 0;
    fake_pcm_pulse_init_calls = 0;
    fake_pcm_process_calls = 0;
    fake_eac3_init_calls = 0;
    fake_eac3_process_calls = 0;
    fake_upmix_enabled = 0;
    fake_preskip_samples = 0;
    fake_output_channels = 0;
    fake_pulseaudio_open_calls = 0;
    fake_pulseaudio_write_calls = 0;
    fake_pulseaudio_close_calls = 0;
    memset(fake_pcm, 0, sizeof(fake_pcm));
}

int ml_engine_get_surround_upmix_status(void) { return 0; }

int dolby_pcm_decoder_has_opus_decoder(void) { return 1; }
int dolby_pcm_decoder_has_ac3_decoder(void) { return 1; }
int dolby_pcm_decoder_has_eac3_decoder(void) { return 1; }
int dolby_pcm_decoder_init(int eac3, int channels)
{
    (void)eac3;
    ++fake_pcm_init_calls;
    fake_output_channels = channels;
    return 0;
}
int dolby_pcm_decoder_init_opus_with_preskip(
    const void *configuration, int channels, uint16_t pre_skip_samples)
{
    (void)configuration;
    ++fake_pcm_opus_init_calls;
    fake_output_channels = channels;
    fake_preskip_samples = pre_skip_samples;
    return 0;
}
int dolby_pcm_decoder_init_opus(const void *configuration, int channels)
{
    return dolby_pcm_decoder_init_opus_with_preskip(configuration, channels, 0);
}
int dolby_pcm_decoder_init_pulseaudio(int eac3, int channels, int sample_rate)
{
    (void)eac3;
    (void)sample_rate;
    ++fake_pcm_pulse_init_calls;
    fake_output_channels = channels;
    return 0;
}
int dolby_pcm_decoder_init_pulseaudio_opus_with_preskip(
    const void *configuration, int channels, int sample_rate,
    uint16_t pre_skip_samples)
{
    (void)configuration;
    (void)sample_rate;
    ++fake_pcm_pulse_init_calls;
    fake_output_channels = channels;
    fake_preskip_samples = pre_skip_samples;
    return 0;
}
int dolby_pcm_decoder_init_pulseaudio_opus(
    const void *configuration, int channels, int sample_rate)
{
    return dolby_pcm_decoder_init_pulseaudio_opus_with_preskip(
        configuration, channels, sample_rate, 0);
}
int dolby_pcm_decoder_set_upmix_enabled(int enabled)
{
    fake_upmix_enabled = enabled;
    return 0;
}
int dolby_pcm_decoder_get_upmix_failure(int *code, uint32_t *count)
{
    if (code) *code = 0;
    if (count) *count = 0;
    return 0;
}
int dolby_pcm_decoder_process_with_trim(
    const uint8_t *data, int size, int stats, uint32_t skip,
    uint32_t discard, const int16_t **pcm, int *samples)
{
    (void)data; (void)size; (void)stats; (void)skip; (void)discard;
    ++fake_pcm_process_calls;
    if (pcm) *pcm = fake_pcm;
    if (samples) *samples = 240;
    return 0;
}
int dolby_pcm_decoder_process(const uint8_t *data, int size, int stats,
    const int16_t **pcm, int *samples)
{
    return dolby_pcm_decoder_process_with_trim(
        data, size, stats, 0, 0, pcm, samples);
}
uint32_t dolby_pcm_decoder_average_latency_us(void) { return 0; }
void dolby_pcm_decoder_cleanup(void) {}

int opus_eac3_transcoder_has_eac3_encoder(void) { return 1; }
int opus_eac3_transcoder_init_with_preskip(
    const void *configuration, int channels, uint16_t pre_skip_samples)
{
    (void)configuration;
    ++fake_eac3_init_calls;
    fake_output_channels = channels;
    fake_preskip_samples = pre_skip_samples;
    return 0;
}
int opus_eac3_transcoder_init(const void *configuration, int channels)
{
    return opus_eac3_transcoder_init_with_preskip(configuration, channels, 0);
}
int opus_eac3_transcoder_process_with_trim(
    const uint8_t *data, int size, int stats, uint32_t skip,
    uint32_t discard, const uint8_t **packet_data, int *packet_sizes,
    int capacity, int *packet_count)
{
    (void)data; (void)size; (void)stats; (void)skip; (void)discard;
    ++fake_eac3_process_calls;
    if (!packet_data || !packet_sizes || !packet_count || capacity < 1)
        return -1;
    packet_data[0] = fake_eac3_packet;
    packet_sizes[0] = (int)sizeof(fake_eac3_packet);
    *packet_count = 1;
    return 0;
}
int opus_eac3_transcoder_process(
    const uint8_t *data, int size, int stats,
    const uint8_t **packet_data, int *packet_sizes,
    int capacity, int *packet_count)
{
    return opus_eac3_transcoder_process_with_trim(
        data, size, stats, 0, 0, packet_data, packet_sizes,
        capacity, packet_count);
}
int opus_eac3_transcoder_set_upmix_enabled(int enabled)
{
    fake_upmix_enabled = enabled;
    return 0;
}
int opus_eac3_transcoder_frame_samples(void) { return 1536; }
int opus_eac3_transcoder_get_upmix_failure(
    int *code, uint32_t *count)
{
    if (code) *code = 0;
    if (count) *count = 0;
    return 0;
}
int opus_eac3_transcoder_get_upmix_failure_diagnostic(
    int *code, int *stage, int *av_error)
{
    if (code) *code = 0;
    if (stage) *stage = 0;
    if (av_error) *av_error = 0;
    return 0;
}
uint32_t opus_eac3_transcoder_average_latency_us(void) { return 0; }
void opus_eac3_transcoder_cleanup(void) {}

int pulseaudio_backend_probe(void) { return 0; }
int pulseaudio_backend_open(int sample_rate, int channels,
    pulseaudio_backend_error_cb error_cb, void *userdata)
{
    (void)sample_rate; (void)channels; (void)error_cb; (void)userdata;
    ++fake_pulseaudio_open_calls;
    return 0;
}
int pulseaudio_backend_write(const int16_t *pcm, int samples_per_channel)
{
    (void)pcm; (void)samples_per_channel;
    ++fake_pulseaudio_write_calls;
    return 0;
}
void pulseaudio_backend_close(void) { ++fake_pulseaudio_close_calls; }
void pulseaudio_backend_get_last_error(char *operation, size_t operation_size,
    int *error_code)
{
    if (operation && operation_size) operation[0] = '\0';
    if (error_code) *error_code = 0;
}
