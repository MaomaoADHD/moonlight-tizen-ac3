#ifndef WMP_SHARED_AV_SCHEDULER_H
#define WMP_SHARED_AV_SCHEDULER_H

#include <stdint.h>

enum {
    WMP_AV_SCHEDULER_NONE = 0,
    WMP_AV_SCHEDULER_VIDEO = 1,
    WMP_AV_SCHEDULER_AUDIO = 2
};

/*
 * Select the earliest currently eligible track head. Video wins equal-PTS
 * ties, matching the merged ordering used by the EMSS shared-scheduler test.
 * A transiently blocked audio head must not stall eligible video.
 */
static inline int wmp_av_scheduler_select(
    int audio_available, uint64_t audio_pts_ns, int audio_blocked,
    int video_available, uint64_t video_pts_ns)
{
    if (video_available &&
        (!audio_available || audio_blocked || video_pts_ns <= audio_pts_ns))
        return WMP_AV_SCHEDULER_VIDEO;
    if (audio_available && !audio_blocked)
        return WMP_AV_SCHEDULER_AUDIO;
    return WMP_AV_SCHEDULER_NONE;
}

#endif
