#include "audio_emss_track_context.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <memory>
#include <thread>

using namespace std::chrono_literals;

struct FakeEmssTrackBundle {
  explicit FakeEmssTrackBundle(uint64_t id) : initialSessionId(id) {}
  uint64_t initialSessionId;
};

int main() {
  // Model the initial GetSessionId() result. There is no seek/reopen cycle:
  // kLow/kUltraLow EMSS has no clock or packet queue to seek within.
  auto track = std::make_shared<FakeEmssTrackBundle>(731);
  const uint64_t initialSessionId = track->initialSessionId;
  std::weak_ptr<FakeEmssTrackBundle> weakTrack = track;
  const void* trackAddress = track.get();
  auto context = std::make_unique<AudioEmssTrackContext>(
      19, initialSessionId, track);
  track.reset();

  auto lease = context->AcquireDelivery();
  assert(lease);
  assert(lease.OwnsResource(trackAddress));
  assert(lease.Generation() == 19);
  assert(lease.SessionId() == 731);

  // The lease represents one direct, synchronous EMSS AppendPacket call.
  // It is deliberately blocked while OnTrackClosed invalidates the context.
  std::atomic<bool> appendEntered{false};
  std::atomic<bool> releaseAppend{false};
  std::atomic<bool> appendReturned{false};
  std::thread append([held = std::move(lease), &appendEntered,
                      &releaseAppend, &appendReturned]() mutable {
    assert(held);
    appendEntered.store(true, std::memory_order_release);
    while (!releaseAppend.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    appendReturned.store(true, std::memory_order_release);
    held = AudioEmssTrackContext::DeliveryLease{};
  });

  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (!appendEntered.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  assert(appendEntered.load(std::memory_order_acquire));

  const auto closeStart = std::chrono::steady_clock::now();
  context->Invalidate();
  assert(std::chrono::steady_clock::now() - closeStart < 100ms);
  assert(!context->IsValid());
  // A delivery already in progress may finish, but no later packet may start.
  assert(!context->AcquireDelivery());
  context.reset();

  // Physical destruction is deferred while AppendPacket still owns its lease.
  assert(!weakTrack.expired());
  assert(!appendReturned.load(std::memory_order_acquire));

  releaseAppend.store(true, std::memory_order_release);
  append.join();
  assert(appendReturned.load(std::memory_order_acquire));
  assert(weakTrack.expired());
  return 0;
}
