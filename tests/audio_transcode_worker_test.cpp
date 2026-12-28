#include "audio_transcode_worker.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

struct ThreadOwnership {
  std::thread::id initialize, process, cleanup, destroy, delivery;
  std::atomic<int> processed{0}, delivered{0};
  std::atomic<bool> retired{false};
};

class FakeProcessor final : public AudioTranscodeProcessor {
public:
  explicit FakeProcessor(std::shared_ptr<ThreadOwnership> state)
      : state_(std::move(state)) {}
  ~FakeProcessor() override {
    state_->destroy = std::this_thread::get_id();
    state_->retired.store(true, std::memory_order_release);
  }
  bool Initialize() override {
    state_->initialize = std::this_thread::get_id();
    return true;
  }
  bool Process(const AudioTranscodeInput& input,
               std::vector<AudioTranscodeOutput>& output) override {
    state_->process = std::this_thread::get_id();
    ++state_->processed;
    AudioTranscodeOutput packet;
    packet.data = input.data;
    packet.ptsUs = input.ptsUs;
    packet.durationUs = 20000;
    output.push_back(std::move(packet));
    return true;
  }
  void Cleanup() override {
    state_->cleanup = std::this_thread::get_id();
  }
private:
  std::shared_ptr<ThreadOwnership> state_;
};

static AudioTranscodeInput MakeInput(int value) {
  AudioTranscodeInput input;
  input.data = {static_cast<uint8_t>(value)};
  input.ptsUs = value * 20000LL;
  input.completionToken = static_cast<uint64_t>(value + 1);
  input.arrivedAt = AudioTranscodeWorker::Clock::now();
  return input;
}

static bool WaitUntil(const std::function<bool()>& predicate) {
  const auto deadline = AudioTranscodeWorker::Clock::now() + 2s;
  while (!predicate() && AudioTranscodeWorker::Clock::now() < deadline) {
    std::this_thread::yield();
  }
  return predicate();
}

int main() {
  // Processing and synchronous delivery must run on the same worker thread.
  auto state = std::make_shared<ThreadOwnership>();
  AudioTranscodeWorker::Limits limits;
  limits.inputMaxPackets = 64;
  limits.inputMaxAge = 100ms;
  std::atomic<int> completed{0}, completionFailures{0};
  AudioTranscodeWorker worker(
      std::make_unique<FakeProcessor>(state),
      [state](AudioTranscodeOutput&&) {
        state->delivery = std::this_thread::get_id();
        ++state->delivered;
        return true;
      }, limits,
      [&](uint64_t token, bool success) {
        assert(token > 0);
        if (!success) ++completionFailures;
        ++completed;
      });

  assert(worker.Start());
  for (int i = 0; i < 40; ++i) assert(worker.Submit(MakeInput(i)));
  assert(WaitUntil([&] { return state->delivered.load() == 40; }));
  assert(WaitUntil([&] { return completed.load() == 40; }));
  worker.Stop();
  worker.WaitForRetirement();

  const auto normalStats = worker.GetStatistics();
  assert(normalStats.inputAccepted == 40);
  assert(normalStats.outputProduced == 40);
  assert(normalStats.outputDelivered == 40);
  assert(completionFailures.load() == 0);
  assert(state->initialize == state->process);
  assert(state->initialize == state->delivery);
  assert(state->initialize == state->cleanup);
  assert(state->initialize == state->destroy);
  assert(!worker.Start());

  // While synchronous EMSS delivery is blocked, Submit() continues to
  // accept input and evicts the oldest pending Opus packets at capacity.
  auto saturationState = std::make_shared<ThreadOwnership>();
  std::atomic<bool> deliveryEntered{false}, releaseDelivery{false};
  std::mutex deliveredMutex;
  std::vector<int> deliveredValues;
  AudioTranscodeWorker::Limits bounded;
  bounded.inputMaxPackets = 3;
  bounded.inputMaxAge = 100ms;

  AudioTranscodeWorker saturationWorker(
      std::make_unique<FakeProcessor>(saturationState),
      [&](AudioTranscodeOutput&& output) {
        saturationState->delivery = std::this_thread::get_id();
        {
          std::lock_guard<std::mutex> lock(deliveredMutex);
          deliveredValues.push_back(output.data.front());
        }
        if (!deliveryEntered.exchange(true, std::memory_order_acq_rel)) {
          while (!releaseDelivery.load(std::memory_order_acquire)) {
            std::this_thread::yield();
          }
        }
        ++saturationState->delivered;
        return true;
      }, bounded);

  assert(saturationWorker.Start());
  assert(saturationWorker.Submit(MakeInput(0)));
  assert(WaitUntil([&] { return deliveryEntered.load(std::memory_order_acquire); }));
  for (int i = 1; i <= 8; ++i) {
    assert(saturationWorker.Submit(MakeInput(i)));
  }
  assert(saturationWorker.GetStatistics().inputDroppedCapacity == 5);
  releaseDelivery.store(true, std::memory_order_release);
  assert(WaitUntil([&] { return saturationState->delivered.load() == 4; }));
  saturationWorker.Stop();
  saturationWorker.WaitForRetirement();

  {
    std::lock_guard<std::mutex> lock(deliveredMutex);
    assert((deliveredValues == std::vector<int>{0, 6, 7, 8}));
  }
  assert(saturationState->initialize == saturationState->process);
  assert(saturationState->initialize == saturationState->delivery);
  assert(saturationState->initialize == saturationState->cleanup);
  assert(saturationState->initialize == saturationState->destroy);

  // Stop invalidates delivery immediately and returns while an already
  // admitted callback remains blocked. Its captured track resources survive
  // until that callback returns; FFmpeg cleanup/destruction stays on worker.
  auto blockedState = std::make_shared<ThreadOwnership>();
  std::atomic<bool> blockedEntered{false}, unblock{false};
  auto callbackResource = std::make_shared<int>(7);
  std::weak_ptr<int> weakResource = callbackResource;
  auto blocked = std::make_unique<AudioTranscodeWorker>(
      std::make_unique<FakeProcessor>(blockedState),
      [&, keepAlive = callbackResource](AudioTranscodeOutput&&) {
        (void)keepAlive;
        blockedEntered.store(true, std::memory_order_release);
        while (!unblock.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
        return true;
      }, bounded);
  callbackResource.reset();

  assert(blocked->Start());
  assert(blocked->Submit(MakeInput(1)));
  assert(WaitUntil([&] { return blockedEntered.load(std::memory_order_acquire); }));
  const auto stopStart = AudioTranscodeWorker::Clock::now();
  blocked->Stop();
  assert(AudioTranscodeWorker::Clock::now() - stopStart < 250ms);
  assert(!weakResource.expired());
  assert(blockedState->cleanup == std::thread::id{});
  assert(blockedState->destroy == std::thread::id{});
  blocked.reset();
  assert(!weakResource.expired());

  unblock.store(true, std::memory_order_release);
  assert(WaitUntil([&] { return blockedState->retired.load(std::memory_order_acquire); }));
  assert(WaitUntil([&] { return weakResource.expired(); }));
  assert(blockedState->initialize == blockedState->process);
  assert(blockedState->initialize == blockedState->cleanup);
  assert(blockedState->initialize == blockedState->destroy);

  // The 100 ms age budget, rather than a fixed queue fill target, governs
  // backlog eviction when a synchronous EMSS call holds the worker.
  auto ageState = std::make_shared<ThreadOwnership>();
  std::atomic<bool> ageDeliveryEntered{false}, releaseAgeDelivery{false};
  std::mutex ageMutex;
  std::vector<int> ageDeliveredValues;
  AudioTranscodeWorker::Limits ageLimits;
  ageLimits.inputMaxPackets = 64;
  ageLimits.inputMaxAge = 100ms;
  AudioTranscodeWorker ageWorker(
      std::make_unique<FakeProcessor>(ageState),
      [&](AudioTranscodeOutput&& output) {
        {
          std::lock_guard<std::mutex> lock(ageMutex);
          ageDeliveredValues.push_back(output.data.front());
        }
        if (!ageDeliveryEntered.exchange(true, std::memory_order_acq_rel)) {
          while (!releaseAgeDelivery.load(std::memory_order_acquire)) {
            std::this_thread::yield();
          }
        }
        ++ageState->delivered;
        return true;
      }, ageLimits);
  assert(ageWorker.Start());
  assert(ageWorker.Submit(MakeInput(0)));
  assert(WaitUntil([&] { return ageDeliveryEntered.load(std::memory_order_acquire); }));
  for (int i = 1; i <= 3; ++i) assert(ageWorker.Submit(MakeInput(i)));
  std::this_thread::sleep_for(120ms);
  assert(ageWorker.Submit(MakeInput(4)));
  assert(ageWorker.GetStatistics().inputDroppedAge == 3);
  releaseAgeDelivery.store(true, std::memory_order_release);
  assert(WaitUntil([&] { return ageState->delivered.load() == 2; }));
  ageWorker.Stop();
  ageWorker.WaitForRetirement();
  {
    std::lock_guard<std::mutex> lock(ageMutex);
    assert((ageDeliveredValues == std::vector<int>{0, 4}));
  }

  // Stale input is rejected immediately rather than being enqueued.
  auto staleState = std::make_shared<ThreadOwnership>();
  AudioTranscodeWorker staleWorker(
      std::make_unique<FakeProcessor>(staleState),
      [](AudioTranscodeOutput&&) { return true; }, bounded);
  assert(staleWorker.Start());
  auto stale = MakeInput(9);
  stale.arrivedAt -= 200ms;
  assert(!staleWorker.Submit(std::move(stale)));
  assert(staleWorker.GetStatistics().inputDroppedAge == 1);
  staleWorker.Stop();
  staleWorker.WaitForRetirement();
  return 0;
}
