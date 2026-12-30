#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stddef.h>
#ifdef FAKE_ECORE_CORE
#include <pthread.h>
#include <time.h>
static pthread_mutex_t fake_ecore_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fake_ecore_changed = PTHREAD_COND_INITIALIZER;
static int fake_ecore_block_next;
static int fake_ecore_sync_waiting;
static int fake_ecore_sync_release;

void fake_ecore_block_next_sync(void)
{
    pthread_mutex_lock(&fake_ecore_mutex);
    fake_ecore_block_next = 1;
    fake_ecore_sync_waiting = 0;
    fake_ecore_sync_release = 0;
    pthread_mutex_unlock(&fake_ecore_mutex);
}

int fake_ecore_wait_for_sync(unsigned timeout_ms)
{
    struct timespec deadline;
    int rc = 0;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += (time_t)(timeout_ms / 1000u);
    deadline.tv_nsec += (long)(timeout_ms % 1000u) * 1000000l;
    if (deadline.tv_nsec >= 1000000000l) {
        ++deadline.tv_sec;
        deadline.tv_nsec -= 1000000000l;
    }
    pthread_mutex_lock(&fake_ecore_mutex);
    while (!fake_ecore_sync_waiting && rc == 0)
        rc = pthread_cond_timedwait(&fake_ecore_changed, &fake_ecore_mutex,
                                    &deadline);
    rc = fake_ecore_sync_waiting;
    pthread_mutex_unlock(&fake_ecore_mutex);
    return rc;
}

void fake_ecore_release_sync(void)
{
    pthread_mutex_lock(&fake_ecore_mutex);
    fake_ecore_sync_release = 1;
    pthread_cond_broadcast(&fake_ecore_changed);
    pthread_mutex_unlock(&fake_ecore_mutex);
}

int ecore_init(void) { return 1; }
int ecore_shutdown(void) { return 0; }
void *ecore_main_loop_thread_safe_call_sync(void *(*callback)(void *), void *data)
{
    pthread_mutex_lock(&fake_ecore_mutex);
    if (fake_ecore_block_next) {
        fake_ecore_block_next = 0;
        fake_ecore_sync_waiting = 1;
        pthread_cond_broadcast(&fake_ecore_changed);
        while (!fake_ecore_sync_release)
            pthread_cond_wait(&fake_ecore_changed, &fake_ecore_mutex);
        fake_ecore_sync_waiting = 0;
        fake_ecore_sync_release = 0;
    }
    pthread_mutex_unlock(&fake_ecore_mutex);
    return callback ? callback(data) : NULL;
}
#endif
#ifdef FAKE_ECORE_WL2
#include <assert.h>
static int display_token;
static int window_token;
static int window_alpha_enabled;
static int window_raise_called;
int ecore_wl2_init(void) { return 1; }
int ecore_wl2_shutdown(void) { return 0; }
void *ecore_wl2_display_connect(const char *name) { (void)name; return &display_token; }
void ecore_wl2_display_disconnect(void *display) { (void)display; }
void *ecore_wl2_window_new(void *display, void *parent,
                           int x, int y, int width, int height)
{
    (void)parent;
    assert(display != NULL);
    assert(x == 0 && y == 0);
    assert(width == 640 && height == 360);
    if (!display || x < 0 || y < 0 || width <= 0 || height <= 0) return NULL;
    return &window_token;
}
void ecore_wl2_window_show(void *window)
{
    (void)window;
    assert(window_alpha_enabled && "local-test window must be transparent before it is shown");
}
void ecore_wl2_window_lower(void *window)
{
    (void)window;
    assert(!"local-test window must not be lowered behind Moonlight");
}
void ecore_wl2_window_raise(void *window)
{
    assert(window == &window_token);
    window_raise_called = 1;
}
void ecore_wl2_window_activate(void *window)
{
    assert(window == &window_token);
    assert(window_raise_called && "local-test window must be raised before activation");
}
void ecore_wl2_window_alpha_set(void *window, unsigned char alpha)
{
    (void)window;
    assert(alpha == 1);
    window_alpha_enabled = 1;
}
void ecore_wl2_window_free(void *window) { (void)window; }
void ecore_wl2_display_flush(void *display) { (void)display; }
void ecore_wl2_display_screen_size_get(void *display, int *width, int *height)
{
    (void)display;
    if (width) *width = 3840;
    if (height) *height = 2160;
}
void ecore_wl2_display_sync(void *display) { (void)display; }
#endif
