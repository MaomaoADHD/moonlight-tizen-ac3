#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef int (*get_int_fn)(int *);
typedef int (*vconf_get_int_fn)(const char *, int *);
typedef int (*check_audio_format_fn)(int);
typedef void (*audio_control_inject_fn)(void);
typedef void *(*audio_control_get_instance_fn)(void);
typedef int (*get_spdif_format_fn)(void *, uint32_t *);
typedef int (*get_earc_state_fn)(int, int *);
typedef int (*arc_receiver_connected_fn)(void);
typedef int (*get_custom_bool_fn)(const char *, uint8_t *);

static pthread_mutex_t query_lock = PTHREAD_MUTEX_INITIALIZER;
static void *avoc_lib, *hdmi_lib, *cec_lib, *sound_lib, *system_info_lib;
static void *vconf_lib, *audio_impl_lib, *audio_glue_lib;
static int audio_control_injected;

#if defined(MOONLIGHT_TV_AUDIO_DIAGNOSTICS_DEBUG)
typedef struct {
    int called;
    int return_code;
    unsigned int raw_value;
    int accepted;
} tv_sid_read_debug;

static int tv_sid_dlopen_ok = -1;
static int tv_sid_dlsym_ok = -1;
static tv_sid_read_debug tv_sid_debug_reads[3];
#endif

static void *open_lib(void **handle, const char *path) {
    if (!*handle) *handle = dlopen(path, RTLD_NOW);
    return *handle;
}
static void *symbol(void *handle, const char *name) {
    return handle ? dlsym(handle, name) : NULL;
}
static int read_int(void *handle, const char *name, int *value) {
    get_int_fn fn = (get_int_fn)symbol(handle, name);
    return fn && fn(value) == 0;
}
#if defined(MOONLIGHT_TV_AUDIO_DIAGNOSTICS_DEBUG)
static int read_bool_key(const char *key, int *value, tv_sid_read_debug *debug) {
    void *handle = open_lib(&system_info_lib, "/usr/lib/libcapi-system-info.so.0.2.1");
    tv_sid_dlopen_ok = handle ? 1 : 0;
    get_custom_bool_fn fn = (get_custom_bool_fn)symbol(handle, "system_info_get_custom_bool");
    tv_sid_dlsym_ok = fn ? 1 : 0;
    if (!fn) return 0;

    uint8_t raw = 0;
    int result = fn(key, &raw);
    if (debug) {
        debug->called = 1;
        debug->return_code = result;
        debug->raw_value = (unsigned int)raw;
        debug->accepted = result == 0 && raw <= 1;
    }
    if (result != 0 || raw > 1) return 0;
    *value = raw;
    return 1;
}
#else
static int read_bool_key(const char *key, int *value) {
    get_custom_bool_fn fn = (get_custom_bool_fn)symbol(
        open_lib(&system_info_lib, "/usr/lib/libcapi-system-info.so.0.2.1"),
        "system_info_get_custom_bool");
    uint8_t raw = 0;
    if (!fn || fn(key, &raw) != 0 || raw > 1) return 0;
    *value = raw;
    return 1;
}
#endif
static int read_spdif(int *value) {
    void *impl = open_lib(&audio_impl_lib, "/usr/lib/libaudio-control-impl-sec.so.0.1");
    void *glue = open_lib(&audio_glue_lib, "/usr/lib/libaudio-control-c-glue.so.0.1");
    audio_control_inject_fn inject = (audio_control_inject_fn)symbol(impl, "_Z26AudioControlSecImpl_Injectv");
    audio_control_get_instance_fn instance_fn = (audio_control_get_instance_fn)symbol(glue, "AudioControl_getInstance");
    void *method = symbol(impl, "_ZN19AudioControlSecImpl17getSpdifOutFormatEP20TZTVAudioSpdifFormat");
    if (!inject || !instance_fn || !method) return 0;
    if (!audio_control_injected) {
        inject();
        audio_control_injected = 1;
    }
    void *instance = instance_fn();
    if (!instance) return 0;
    void **vtable = *(void ***)instance;
    if (!vtable) return 0;
    int found = 0;
    for (int i = 0; i < 32; ++i) {
        if (vtable[i] == method) { found = 1; break; }
    }
    if (!found) return 0;
    uint32_t raw = 0;
    if (((get_spdif_format_fn)method)(instance, &raw) != 0 || raw > 6) return 0;
    *value = (int)raw;
    return 1;
}

/* Returns zero only when the JSON snapshot could not be written. Individual
 * firmware reads are optional and represented as null when unavailable. */
int moonlight_tv_audio_diagnostics_query_json(char *buffer, size_t capacity,
                                               int expected_channels) {
    int avoc = -1, spdif = -1, pass = -1, earc_enabled = -1, earc_active = -1;
    int arc_connected = -1, speaker = -1, sid_optical_out = -1;
    int sid_optical = -1, sid_audio_out = -1, cec_codec = -1;
    int has_avoc, has_spdif, has_pass, has_earc_enabled, has_earc_active;
    int has_arc, has_speaker, has_sid_optical_out, has_sid_optical;
    int has_sid_audio_out, has_cec;
    (void)expected_channels;
    if (!buffer || capacity == 0) return 0;

    pthread_mutex_lock(&query_lock);
    void *avoc_handle = open_lib(&avoc_lib, "/usr/lib/libavoc.so");
    has_spdif = read_spdif(&spdif);
    has_avoc = read_int(avoc_handle, "avoc_get_audio_format", &avoc) &&
               (avoc == 3 || avoc == 7 || avoc == 8);
    check_audio_format_fn check = (check_audio_format_fn)symbol(avoc_handle, "avoc_check_audio_format");
    has_pass = check && ((pass = check(7)) == 0 || pass == 1);
    has_earc_enabled = read_int(avoc_handle, "avoc_get_earc_enable", &earc_enabled) &&
                       (earc_enabled == 0 || earc_enabled == 1);

    get_earc_state_fn earc_fn = (get_earc_state_fn)symbol(
        open_lib(&hdmi_lib, "/usr/lib/libhdmi-control.so.0.1"),
        "secvideo_hdmisw_getEARCDriverState");
    has_earc_active = earc_fn && earc_fn(1, &earc_active) == 0 &&
                      (earc_active == 0 || earc_active == 1);

    arc_receiver_connected_fn arc_fn = (arc_receiver_connected_fn)symbol(
        open_lib(&cec_lib, "/usr/lib/libhdmicec-api.so.0.18.18"),
        "cec_is_receiver_connected_in_arc_port");
    if (arc_fn) {
        arc_connected = arc_fn();
        has_arc = arc_connected == 0 || arc_connected == 1;
    } else has_arc = 0;

    has_speaker = read_int(open_lib(&sound_lib,
        "/usr/lib/libcapi-media-sound-manager-tv.so.0.1.3"),
        "sound_manager_get_speaker_selection", &speaker) &&
        speaker >= 0 && speaker <= 32;

#if defined(MOONLIGHT_TV_AUDIO_DIAGNOSTICS_DEBUG)
    memset(tv_sid_debug_reads, 0, sizeof(tv_sid_debug_reads));
    tv_sid_dlopen_ok = -1;
    tv_sid_dlsym_ok = -1;
    has_sid_optical_out = read_bool_key("TV_SID_AUDIO_OUT_OPTICAL", &sid_optical_out,
                                        &tv_sid_debug_reads[0]);
    has_sid_optical = read_bool_key("TV_SID_OPTICAL", &sid_optical,
                                    &tv_sid_debug_reads[1]);
    has_sid_audio_out = read_bool_key("TV_SID_AUDIO_OUT", &sid_audio_out,
                                      &tv_sid_debug_reads[2]);
#else
    has_sid_optical_out = read_bool_key("TV_SID_AUDIO_OUT_OPTICAL", &sid_optical_out);
    has_sid_optical = read_bool_key("TV_SID_OPTICAL", &sid_optical);
    has_sid_audio_out = read_bool_key("TV_SID_AUDIO_OUT", &sid_audio_out);
#endif

    vconf_get_int_fn vconf = (vconf_get_int_fn)symbol(
        open_lib(&vconf_lib, "/usr/lib/libvconf.so.0.3.1"), "vconf_get_int");
    has_cec = vconf && vconf("memory/cec-service/receiver_cec_codec_support", &cec_codec) == 0 &&
              cec_codec >= 0 && cec_codec <= 3;
    pthread_mutex_unlock(&query_lock);

    char speaker_json[16];
    if (has_speaker) snprintf(speaker_json, sizeof(speaker_json), "%d", speaker);
    else strcpy(speaker_json, "null");

#if defined(MOONLIGHT_TV_AUDIO_DIAGNOSTICS_DEBUG)
    char tv_sid_debug_json[768];
    snprintf(tv_sid_debug_json, sizeof(tv_sid_debug_json),
        ",\"tvSidNativeDiagnostics\":{"
        "\"dlopenOk\":%d,\"dlsymOk\":%d,\"reads\":["
        "{\"key\":\"TV_SID_AUDIO_OUT_OPTICAL\",\"called\":%s,\"returnCode\":%d,\"rawValue\":%u,\"accepted\":%s},"
        "{\"key\":\"TV_SID_OPTICAL\",\"called\":%s,\"returnCode\":%d,\"rawValue\":%u,\"accepted\":%s},"
        "{\"key\":\"TV_SID_AUDIO_OUT\",\"called\":%s,\"returnCode\":%d,\"rawValue\":%u,\"accepted\":%s}]}",
        tv_sid_dlopen_ok, tv_sid_dlsym_ok,
        tv_sid_debug_reads[0].called ? "true" : "false",
        tv_sid_debug_reads[0].return_code, tv_sid_debug_reads[0].raw_value,
        tv_sid_debug_reads[0].accepted ? "true" : "false",
        tv_sid_debug_reads[1].called ? "true" : "false",
        tv_sid_debug_reads[1].return_code, tv_sid_debug_reads[1].raw_value,
        tv_sid_debug_reads[1].accepted ? "true" : "false",
        tv_sid_debug_reads[2].called ? "true" : "false",
        tv_sid_debug_reads[2].return_code, tv_sid_debug_reads[2].raw_value,
        tv_sid_debug_reads[2].accepted ? "true" : "false");
#else
    const char *tv_sid_debug_json = "";
#endif

    int written = snprintf(buffer, capacity,
        "{\"avocAudioFormat\":%s,\"spdifOutFormat\":%s,"
        "\"passThroughAvailable\":%s,\"avocEarcEnabled\":%s,"
        "\"earcLinkActive\":%s,\"arcReceiverConnected\":%s,"
        "\"speakerSelection\":%s,\"tvSidAudioOutOptical\":%s,"
        "\"tvSidOptical\":%s,\"tvSidAudioOut\":%s,"
        "\"receiverCecCodecSupport\":%s,\"opticalOutputSelected\":null%s}",
        has_avoc ? (avoc == 3 ? "3" : avoc == 7 ? "7" : "8") : "null",
        has_spdif ? (spdif == 0 ? "0" : spdif == 1 ? "1" : spdif == 2 ? "2" :
                     spdif == 3 ? "3" : spdif == 4 ? "4" : spdif == 5 ? "5" : "6") : "null",
        has_pass ? (pass ? "true" : "false") : "null",
        has_earc_enabled ? (earc_enabled ? "true" : "false") : "null",
        has_earc_active ? (earc_active ? "true" : "false") : "null",
        has_arc ? (arc_connected ? "true" : "false") : "null",
        speaker_json,
        has_sid_optical_out ? (sid_optical_out ? "true" : "false") : "null",
        has_sid_optical ? (sid_optical ? "true" : "false") : "null",
        has_sid_audio_out ? (sid_audio_out ? "true" : "false") : "null",
        has_cec ? (cec_codec == 0 ? "0" : cec_codec == 1 ? "1" : cec_codec == 2 ? "2" : "3") : "null",
        tv_sid_debug_json);
    return written >= 0 && (size_t)written < capacity;
}
