#include "audio_transcode_session.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

struct TaggedOutput {
  uint64_t generation;
  uint64_t emssSessionId;
};

int main() {
  AudioTranscodeSessionCoordinator coordinator;
  const auto first = coordinator.Open(1001);
  assert(coordinator.Accepts(first));

  // Work and output retain the immutable identity of their originating track.
  const TaggedOutput stale{first.generation, first.emssSessionId};
  assert(stale.generation == first.generation);

  assert(coordinator.Close(first));
  assert(!coordinator.Accepts(first));

  const auto second = coordinator.Open(1002);
  assert(second.generation > first.generation);
  assert(second.emssSessionId != first.emssSessionId);
  assert(coordinator.Accepts(second));
  assert(!coordinator.Accepts(first));

  // A delayed completion from the old worker cannot close the replacement.
  assert(!coordinator.Close(first));
  assert(coordinator.Accepts(second));

  // Repeated close is idempotently rejected and does not affect a new session.
  assert(coordinator.Close(second));
  assert(!coordinator.Close(second));
  const auto third = coordinator.Open(1003);
  assert(coordinator.Accepts(third));

  // Race admission against invalidation. After Close returns, no subsequent
  // admission check for that token may succeed.
  std::atomic<bool> run{true};
  std::atomic<unsigned> accepted{0};
  std::thread producer([&] {
    while (run.load(std::memory_order_acquire)) {
      if (coordinator.Accepts(third)) {
        accepted.fetch_add(1, std::memory_order_relaxed);
      }
    }
  });
  std::this_thread::sleep_for(5ms);
  assert(coordinator.Close(third));
  run.store(false, std::memory_order_release);
  producer.join();
  assert(!coordinator.Accepts(third));

  // Invalidation is non-blocking even when an unrelated delivery callback is
  // stalled. This models the logical close boundary, not a Samsung API call.
  const auto fourth = coordinator.Open(1004);
  std::atomic<bool> deliveryEntered{false};
  std::atomic<bool> releaseDelivery{false};
  std::atomic<bool> lateDeliveryAccepted{true};
  std::thread blockedDelivery([&] {
    deliveryEntered.store(true, std::memory_order_release);
    while (!releaseDelivery.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    // The final generation check occurs after the callback's simulated wait,
    // immediately before it would attempt the EMSS append.
    lateDeliveryAccepted.store(coordinator.Accepts(fourth),
                               std::memory_order_release);
  });
  while (!deliveryEntered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  const auto before = std::chrono::steady_clock::now();
  assert(coordinator.Close(fourth));
  const auto closeTime = std::chrono::steady_clock::now() - before;
  assert(closeTime < 100ms);
  releaseDelivery.store(true, std::memory_order_release);
  blockedDelivery.join();
  assert(!lateDeliveryAccepted.load(std::memory_order_acquire));

  // A late worker completion is rejected after close/reopen.
  const auto fifth = coordinator.Open(1005);
  assert(!coordinator.Accepts(fourth));
  assert(coordinator.Accepts(fifth));
  coordinator.CloseCurrent();
  assert(!coordinator.Accepts(fifth));
  return 0;
}
