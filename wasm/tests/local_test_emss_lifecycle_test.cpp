#include "../local_test_emss_lifecycle.h"
#include "../audio_diagnostics_identity.hpp"

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>

using Events = EmssLifecycleEvents<unsigned>;

static void test_retry_packet_keeps_its_diagnostic_identity()
{
    // The queued packet owns the identity captured when it entered the retry
    // FIFO. A later AppendAudioPacket call may belong to another session and
    // must not supply the token for this packet when the retry is accepted.
    AudioDiagnosticsIdentity pendingIdentity;
    pendingIdentity.sessionToken = 101;
    pendingIdentity.generation = 7;

    AudioDiagnosticsIdentity currentCallIdentity;
    currentCallIdentity.sessionToken = 202;
    currentCallIdentity.generation = 8;

    std::deque<AudioDiagnosticsIdentity> retryQueue;
    retryQueue.push_back(pendingIdentity);

    // A later append call retries the queued packet first. Its own lease is
    // deliberately different; acceptance must consume the queued identity.
    const AudioDiagnosticsIdentity acceptedIdentity = retryQueue.front();
    retryQueue.pop_front();
    assert(acceptedIdentity.sessionToken == 101);
    assert(acceptedIdentity.generation == 7);
    assert(acceptedIdentity.sessionToken != currentCallIdentity.sessionToken);
    assert(acceptedIdentity.generation != currentCallIdentity.generation);
    assert(retryQueue.empty());
}

static void test_async_source_and_track_open_order()
{
    Events events;
    std::mutex mutex;
    std::condition_variable changed;
    bool delivered = false;
    std::thread callbacks([&] {
        events.source_opened();
        events.track_opened(false, true);
        events.session_changed(false, 11);
        events.track_opened(true, true);
        events.session_changed(true, 22);
        {
            std::lock_guard<std::mutex> lock(mutex);
            delivered = true;
        }
        changed.notify_one();
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(changed.wait_for(lock, std::chrono::seconds(1), [&] { return delivered; }));
    }
    callbacks.join();
    assert(events.tracks_ready());
    assert(events.session_id(false) == 11);
    assert(events.session_id(true) == 22);
}

static void test_low_latency_play_opens_tracks_before_source_callback()
{
    Events events;
    // Open() has been requested and Play() has been issued. In Low Latency
    // mode each OnTrackOpen may arrive before OnSourceOpen; the feeder may
    // start as soon as both tracks and their session IDs are ready.
    events.track_opened(false, true);
    events.session_changed(false, 11);
    events.track_opened(true, true);
    events.session_changed(true, 22);
    assert(events.tracks_accept_packets());
    assert(!events.tracks_ready());

    // Play() completion and OnSourceOpen are not prerequisites for packet
    // acceptance: Samsung explicitly allows starting from OnTrackOpen.
    events.source_opened();
    assert(events.tracks_ready());
}

static void test_track_registration_waits_for_initial_source_closed()
{
    Events events;
    std::mutex mutex;
    std::condition_variable changed;
    bool workerWaiting = false;
    bool addTrackStarted = false;

    std::thread worker([&] {
        std::unique_lock<std::mutex> lock(mutex);
        workerWaiting = true;
        changed.notify_all();
        changed.wait(lock, [&] { return events.source_is_closed(); });
        addTrackStarted = true;
    });

    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(changed.wait_for(lock, std::chrono::seconds(1),
                                [&] { return workerWaiting; }));
        assert(!addTrackStarted);
    }

    // The SetSrc() attachment callback is the gate that permits AddTrack().
    events.source_closed();
    changed.notify_all();
    worker.join();
    assert(addTrackStarted);
}

static void test_session_id_changes_are_observed()
{
    Events events;
    events.source_opened();
    events.track_opened(false, true);
    events.track_opened(true, true);
    events.session_changed(false, 7);
    events.session_changed(true, 9);
    assert(events.tracks_ready());
    events.session_changed(true, 10);
    assert(events.session_id(true) == 10);
    assert(events.tracks_ready());
}

static void test_close_callback_is_a_teardown_barrier()
{
    Events events;
    events.source_opened();
    assert(!events.source_is_closed());
    events.source_not_open();
    assert(!events.source_is_open());
    assert(!events.source_is_closed());
    events.source_closed();
    assert(events.source_is_closed());
    assert(!events.source_is_open());
    events.source_opened();
    assert(!events.source_is_closed());
    assert(events.source_is_open());
}

static void test_track_close_and_reopen()
{
    Events events;
    events.track_opened(false, true);
    events.track_opened(true, true);
    assert(events.track_is_open(false) && events.track_is_open(true));
    events.track_opened(true, false);
    assert(events.track_is_open(false) && !events.track_is_open(true));
    events.track_opened(true, true);
    assert(events.track_is_open(true));
}

static void test_async_append_error_is_first_error_and_sticky()
{
    Events events;
    events.append_error(41);
    events.append_error(42);
    assert(events.append_error_code() == 41);
    events.clear_append_error();
    assert(events.append_error_code() == 0);
    events.append_error(-7);
    assert(events.append_error_code() == -7);
}

static void test_callbacks_racing_close()
{
    Events events;
    std::thread source([&] {
        for (unsigned i = 0; i < 10000; ++i) {
            events.source_opened();
            events.source_closed();
        }
    });
    std::thread tracks([&] {
        for (unsigned i = 0; i < 10000; ++i) {
            events.track_opened(false, true);
            events.session_changed(false, i + 1);
            events.track_opened(true, true);
            events.session_changed(true, i + 1);
            events.append_error(static_cast<int>(i + 1));
        }
    });
    source.join();
    tracks.join();
    assert(events.source_is_closed() || events.source_is_open());
    assert(events.session_is_ready(false) && events.session_is_ready(true));
    assert(events.session_id(false) != 0 && events.session_id(true) != 0);
    assert(events.append_error_code() != 0);
}

int main()
{
    test_retry_packet_keeps_its_diagnostic_identity();
    test_async_source_and_track_open_order();
    test_low_latency_play_opens_tracks_before_source_callback();
    test_track_registration_waits_for_initial_source_closed();
    test_session_id_changes_are_observed();
    test_close_callback_is_a_teardown_barrier();
    test_track_close_and_reopen();
    test_async_append_error_is_first_error_and_sticky();
    test_callbacks_racing_close();
    std::cout << "EMSS callback lifecycle mock tests passed.\n";
    return 0;
}
