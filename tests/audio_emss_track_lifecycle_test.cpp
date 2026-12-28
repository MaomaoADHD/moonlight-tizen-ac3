#include "audio_emss_track_lifecycle.hpp"

#include <cassert>
#include <cstdint>

int main() {
  AudioEmssTrackLifecycle lifecycle;

  // EMSS may report the session ID before opening the track.
  const auto first = lifecycle.BeginRegistration();
  assert(lifecycle.OnSessionIdChanged(first, 4101));
  assert(!lifecycle.TakeReadySession());
  assert(lifecycle.OnTrackOpen(first));
  auto firstSession = lifecycle.TakeReadySession();
  assert(firstSession);
  assert(firstSession->emssSessionId == 4101);
  assert(lifecycle.IsReady(first));
  assert(lifecycle.IsCurrent(*firstSession));
  assert(!lifecycle.TakeReadySession());

  // Or the track may open before the session ID becomes available.
  assert(lifecycle.OnTrackClosed(first));
  assert(!lifecycle.IsCurrent(*firstSession));
  const auto second = lifecycle.BeginRegistration();
  assert(lifecycle.OnTrackOpen(second));
  assert(!lifecycle.TakeReadySession());
  assert(lifecycle.OnSessionIdChanged(second, 4102));
  auto secondSession = lifecycle.TakeReadySession();
  assert(secondSession);
  assert(secondSession->emssSessionId == 4102);
  assert(secondSession->generation > firstSession->generation);

  // Delayed callbacks carrying the previous registration identity are stale.
  assert(!lifecycle.OnTrackClosed(first));
  assert(!lifecycle.OnSessionIdChanged(first, 9999));
  assert(!lifecycle.OnTrackOpen(first));
  assert(lifecycle.IsReady(second));
  assert(lifecycle.IsCurrent(*secondSession));

  // Close/reopen invalidates old generation; a new registration must collect
  // both signals again before it can admit audio.
  assert(lifecycle.OnTrackClosed(second));
  const auto third = lifecycle.BeginRegistration();
  assert(!lifecycle.TakeReadySession());
  assert(lifecycle.OnSessionIdChanged(third, 4103));
  assert(!lifecycle.TakeReadySession());
  assert(lifecycle.OnTrackOpen(third));
  auto thirdSession = lifecycle.TakeReadySession();
  assert(thirdSession);
  assert(thirdSession->emssSessionId == 4103);
  assert(!lifecycle.IsCurrent(*secondSession));
  assert(lifecycle.IsCurrent(*thirdSession));

  // Invalidation is safe and idempotent, including before a track is ready.
  lifecycle.Invalidate();
  assert(!lifecycle.IsCurrent(*thirdSession));
  lifecycle.Invalidate();
  const auto fourth = lifecycle.BeginRegistration();
  assert(lifecycle.OnTrackOpen(fourth));
  assert(!lifecycle.TakeReadySession());
  return 0;
}
