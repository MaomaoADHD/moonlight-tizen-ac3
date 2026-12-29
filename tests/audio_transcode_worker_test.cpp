#include "audio_transcode_worker.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <map>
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
  AudioTranscodeWorker::Limits fiveHundredMs;
  fiveHundredMs.inputMaxAge = 500ms;
  fiveHundredMs.inputPacketDuration = 5ms;
  assert(fiveHundredMs.MaxPendingPackets() == 100);
  fiveHundredMs.inputMaxAge = 250ms;
  assert(fiveHundredMs.MaxPendingPackets() == 50);

  // Processing and synchronous delivery must run on the same worker thread.
  auto state = std::make_shared<ThreadOwnership>();
  AudioTranscodeWorker::Limits limits;
  limits.inputMaxAge = 800ms;
  limits.inputPacketDuration = 20ms;
  assert(limits.MaxPendingPackets() == 40);
  std::atomic<int> completed{0}, completionFailures{0};
  std::mutex retirementMutex;
  AudioTranscodeWorker::Statistics retiredStatistics;
  std::atomic<int> retirementCalls{0};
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
      },
      [&](const AudioTranscodeWorker::Statistics& statistics) {
        std::lock_guard<std::mutex> lock(retirementMutex);
        retiredStatistics = statistics;
        ++retirementCalls;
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
  assert(retirementCalls.load() == 1);
  {
    std::lock_guard<std::mutex> lock(retirementMutex);
    assert(retiredStatistics.inputProcessed == 40);
    assert(retiredStatistics.outputDelivered == 40);
  }
  assert(state->initialize == state->process);
  assert(state->initialize == state->delivery);
  assert(state->initialize == state->cleanup);
  assert(state->initialize == state->destroy);
  assert(!worker.Start());

  // Utilization measures queued backlog, not the age or duration of the
  // packet currently being processed. The active packet still consumes one
  // admission slot, reducing the queue capacity by one.
  std::atomic<bool> measuredProcessEntered{false}, releaseMeasuredProcess{false};
  class MeasuredDelayProcessor final : public AudioTranscodeProcessor {
  public:
    MeasuredDelayProcessor(std::atomic<bool>& entered, std::atomic<bool>& release)
        : entered_(entered), release_(release) {}
    bool Initialize() override { return true; }
    bool Process(const AudioTranscodeInput& input,
                 std::vector<AudioTranscodeOutput>& output) override {
      entered_.store(true, std::memory_order_release);
      while (!release_.load(std::memory_order_acquire)) std::this_thread::yield();
      AudioTranscodeOutput packet;
      packet.data = input.data;
      packet.durationUs = 20000;
      output.push_back(std::move(packet));
      return true;
    }
    void Cleanup() override {}
  private:
    std::atomic<bool>& entered_;
    std::atomic<bool>& release_;
  };
  AudioTranscodeWorker::Limits measuredLimits;
  measuredLimits.inputMaxAge = 100ms;
  measuredLimits.inputPacketDuration = 20ms;
  std::atomic<bool> measuredDelivered{false};
  AudioTranscodeWorker measuredWorker(
      std::make_unique<MeasuredDelayProcessor>(measuredProcessEntered, releaseMeasuredProcess),
      [&](AudioTranscodeOutput&&) {
        measuredDelivered.store(true, std::memory_order_release);
        return true;
      }, measuredLimits);
  assert(measuredWorker.Start());
  assert(measuredWorker.Submit(MakeInput(50)));
  assert(WaitUntil([&] { return measuredProcessEntered.load(std::memory_order_acquire); }));
  assert(measuredWorker.GetBufferUtilizationPercent() == 0);
  assert(measuredWorker.Submit(MakeInput(51)));
  assert(measuredWorker.Submit(MakeInput(52)));
  const int queuedUtilization = measuredWorker.GetBufferUtilizationPercent();
  assert(queuedUtilization == 50);
  releaseMeasuredProcess.store(true, std::memory_order_release);
  assert(WaitUntil([&] { return measuredWorker.GetStatistics().inputProcessed == 3; }));
  assert(measuredWorker.GetBufferUtilizationPercent() == 0);
  measuredWorker.Stop();
  measuredWorker.WaitForRetirement();

  // While synchronous EMSS delivery is blocked, Submit() continues to
  // accept input and evicts the oldest pending Opus packets at capacity.
  auto saturationState = std::make_shared<ThreadOwnership>();
  std::atomic<bool> deliveryEntered{false}, releaseDelivery{false};
  std::mutex deliveredMutex;
  std::vector<int> deliveredValues;
  AudioTranscodeWorker::Limits bounded;
  bounded.inputMaxAge = 60ms;
  bounded.inputPacketDuration = 20ms;
  assert(bounded.MaxPendingPackets() == 3);

  std::mutex saturationCompletionMutex;
  std::map<uint64_t, bool> saturationCompletions;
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
      }, bounded,
      [&](uint64_t token, bool success) {
        std::lock_guard<std::mutex> lock(saturationCompletionMutex);
        assert(saturationCompletions.emplace(token, success).second);
      });

  assert(saturationWorker.Start());
  assert(saturationWorker.Submit(MakeInput(0)));
  assert(WaitUntil([&] { return deliveryEntered.load(std::memory_order_acquire); }));
  // A packet held only in synchronous EMSS delivery is no longer FFmpeg work.
  assert(saturationWorker.GetBufferUtilizationPercent() == 0);
  for (int i = 1; i <= 8; ++i) {
    assert(saturationWorker.Submit(MakeInput(i)));
  }
  std::this_thread::sleep_for(10ms);
  const int queuedUtilization = saturationWorker.GetBufferUtilizationPercent();
  assert(queuedUtilization == 100);
  assert(saturationWorker.GetStatistics().inputDroppedCapacity == 6);
  releaseDelivery.store(true, std::memory_order_release);
  assert(WaitUntil([&] { return saturationState->delivered.load() == 3; }));
  saturationWorker.Stop();
  saturationWorker.WaitForRetirement();

  {
    std::lock_guard<std::mutex> lock(deliveredMutex);
    assert((deliveredValues == std::vector<int>{0, 7, 8}));
  }
  assert(saturationState->initialize == saturationState->process);
  assert(saturationState->initialize == saturationState->delivery);
  assert(saturationState->initialize == saturationState->cleanup);
  assert(saturationState->initialize == saturationState->destroy);
  {
    std::lock_guard<std::mutex> lock(saturationCompletionMutex);
    assert(saturationCompletions.size() == 9);
    assert(saturationCompletions.at(1));
    for (uint64_t token = 2; token <= 7; ++token)
      assert(!saturationCompletions.at(token));
    for (uint64_t token = 8; token <= 9; ++token)
      assert(saturationCompletions.at(token));
  }

  // Stop invalidates delivery immediately and returns while an already
  // admitted callback remains blocked. Its captured track resources survive
  // until that callback returns; FFmpeg cleanup/destruction stays on worker.
  auto blockedState = std::make_shared<ThreadOwnership>();
  std::atomic<bool> blockedEntered{false}, unblock{false};
  auto callbackResource = std::make_shared<int>(7);
  std::weak_ptr<int> weakResource = callbackResource;
  std::mutex blockedCompletionMutex;
  std::map<uint64_t, bool> blockedCompletions;
  auto blocked = std::make_unique<AudioTranscodeWorker>(
      std::make_unique<FakeProcessor>(blockedState),
      [&, keepAlive = callbackResource](AudioTranscodeOutput&&) {
        (void)keepAlive;
        blockedEntered.store(true, std::memory_order_release);
        while (!unblock.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
        return true;
      }, bounded,
      [&](uint64_t token, bool success) {
        std::lock_guard<std::mutex> lock(blockedCompletionMutex);
        assert(blockedCompletions.emplace(token, success).second);
      });
  callbackResource.reset();

  assert(blocked->Start());
  assert(blocked->Submit(MakeInput(1)));
  assert(WaitUntil([&] { return blockedEntered.load(std::memory_order_acquire); }));
  assert(blocked->Submit(MakeInput(2)));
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
  {
    std::lock_guard<std::mutex> lock(blockedCompletionMutex);
    assert(blockedCompletions.size() == 2);
    assert(blockedCompletions.at(2));
    assert(!blockedCompletions.at(3));
  }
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
  ageLimits.inputMaxAge = 100ms;
  ageLimits.inputPacketDuration = 20ms;
  std::mutex ageCompletionMutex;
  std::map<uint64_t, bool> ageCompletions;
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
      }, ageLimits,
      [&](uint64_t token, bool success) {
        std::lock_guard<std::mutex> lock(ageCompletionMutex);
        assert(ageCompletions.emplace(token, success).second);
      });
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
  {
    std::lock_guard<std::mutex> lock(ageCompletionMutex);
    assert(ageCompletions.size() == 5);
    assert(ageCompletions.at(1));
    assert(!ageCompletions.at(2));
    assert(!ageCompletions.at(3));
    assert(!ageCompletions.at(4));
    assert(ageCompletions.at(5));
  }
  assert(ageWorker.GetStatistics().outputDroppedAge == 0);
  assert(ageWorker.GetStatistics().maxDeliveryDurationUs >= 100000);
  assert(ageWorker.GetStatistics().maxInputToDeliveryCompleteUs >= 100000);

  // Stale input is rejected immediately rather than being enqueued.
  auto staleState = std::make_shared<ThreadOwnership>();
  std::atomic<int> staleCompletionCount{0};
  std::atomic<bool> staleCompletionSuccess{true};
  AudioTranscodeWorker staleWorker(
      std::make_unique<FakeProcessor>(staleState),
      [](AudioTranscodeOutput&&) { return true; }, bounded,
      [&](uint64_t token, bool success) {
        assert(token == 10);
        ++staleCompletionCount;
        staleCompletionSuccess.store(success, std::memory_order_release);
      });
  assert(staleWorker.Start());
  auto stale = MakeInput(9);
  stale.completionToken = 10;
  stale.arrivedAt -= 200ms;
  assert(!staleWorker.Submit(std::move(stale)));
  assert(staleWorker.GetStatistics().inputDroppedAge == 1);
  assert(staleCompletionCount.load() == 1);
  assert(!staleCompletionSuccess.load(std::memory_order_acquire));
  staleWorker.Stop();
  staleWorker.WaitForRetirement();

  // A generation change resets decoder/encoder state before accepting new
  // input, so no delayed samples from the previous track can cross the boundary.
  struct ResetAudit {
    std::atomic<int> initialize{0}, cleanup{0}, process{0};
    std::atomic<int> delivered{0};
  };
  class ResetProcessor final : public AudioTranscodeProcessor {
  public:
    explicit ResetProcessor(std::shared_ptr<ResetAudit> audit) : audit_(audit) {}
    bool Initialize() override { ++audit_->initialize; return true; }
    bool Process(const AudioTranscodeInput& input,
                 std::vector<AudioTranscodeOutput>& output) override {
      ++audit_->process;
      AudioTranscodeOutput packet;
      packet.data = input.data;
      packet.durationUs = 20000;
      packet.sessionId = input.sessionId;
      packet.generation = input.generation;
      output.push_back(std::move(packet));
      return true;
    }
    void Cleanup() override { ++audit_->cleanup; }
  private:
    std::shared_ptr<ResetAudit> audit_;
  };
  auto resetAudit = std::make_shared<ResetAudit>();
  AudioTranscodeWorker resetWorker(
      std::make_unique<ResetProcessor>(resetAudit),
      [resetAudit](AudioTranscodeOutput&& packet) {
        assert(packet.generation == (packet.data.front() == 1 ? 10u : 11u));
        ++resetAudit->delivered;
        return true;
      }, bounded);
  assert(resetWorker.Start());
  auto generationOne = MakeInput(1);
  generationOne.sessionId = 100;
  generationOne.generation = 10;
  auto generationTwo = MakeInput(2);
  generationTwo.sessionId = 101;
  generationTwo.generation = 11;
  assert(resetWorker.Submit(std::move(generationOne)));
  assert(resetWorker.Submit(std::move(generationTwo)));
  assert(WaitUntil([&] { return resetAudit->delivered.load() == 2; }));
  resetWorker.Stop();
  resetWorker.WaitForRetirement();
  assert(resetAudit->initialize.load() == 2);
  assert(resetAudit->cleanup.load() == 2);
  assert(resetWorker.GetStatistics().generationResets == 1);
  assert(resetWorker.GetStatistics().generationResetFailures == 0);

  // A successful Process() can still become stale before delivery. The worker
  // drops that output and fails its completion token without calling EMSS.
  class SlowProcessor final : public AudioTranscodeProcessor {
  public:
    bool Initialize() override { return true; }
    bool Process(const AudioTranscodeInput& input,
                 std::vector<AudioTranscodeOutput>& output) override {
      std::this_thread::sleep_for(120ms);
      AudioTranscodeOutput packet;
      packet.data = input.data;
      packet.durationUs = 20000;
      packet.sessionId = input.sessionId;
      packet.generation = input.generation;
      output.push_back(std::move(packet));
      return true;
    }
    void Cleanup() override {}
  };
  std::atomic<int> slowDeliveries{0};
  std::atomic<int> slowCompletions{0};
  std::atomic<bool> slowCompletionSuccess{true};
  AudioTranscodeWorker slowWorker(
      std::make_unique<SlowProcessor>(),
      [&](AudioTranscodeOutput&&) { ++slowDeliveries; return true; },
      ageLimits,
      [&](uint64_t token, bool success) {
        assert(token == 11);
        ++slowCompletions;
        slowCompletionSuccess.store(success, std::memory_order_release);
      });
  assert(slowWorker.Start());
  auto slowInput = MakeInput(10);
  slowInput.completionToken = 11;
  assert(slowWorker.Submit(std::move(slowInput)));
  assert(WaitUntil([&] { return slowCompletions.load() == 1; }));
  slowWorker.Stop();
  slowWorker.WaitForRetirement();
  assert(slowDeliveries.load() == 0);
  assert(!slowCompletionSuccess.load(std::memory_order_acquire));
  assert(slowWorker.GetStatistics().outputDroppedAge == 1);
  assert(slowWorker.GetStatistics().maxProcessDurationUs >= 100000);
  assert(slowWorker.GetStatistics().maxOutputAgeAtDeliveryStartUs >= 100000);

  // Output may represent older buffered samples than the input that caused
  // FFmpeg to emit them. Enforce the budget against the processor's source age.
  class OldBufferedOutputProcessor final : public AudioTranscodeProcessor {
  public:
    bool Initialize() override { return true; }
    bool Process(const AudioTranscodeInput& input,
                 std::vector<AudioTranscodeOutput>& output) override {
      AudioTranscodeOutput packet;
      packet.data = input.data;
      packet.durationUs = 20000;
      packet.sessionId = input.sessionId;
      packet.generation = input.generation;
      packet.sourceArrivedAt = input.arrivedAt - 150ms;
      output.push_back(std::move(packet));
      return true;
    }
    void Cleanup() override {}
  };
  std::atomic<int> oldSourceDeliveries{0};
  std::atomic<int> oldSourceCompletions{0};
  AudioTranscodeWorker oldSourceWorker(
      std::make_unique<OldBufferedOutputProcessor>(),
      [&](AudioTranscodeOutput&&) { ++oldSourceDeliveries; return true; },
      ageLimits,
      [&](uint64_t token, bool success) {
        assert(token == 13);
        assert(!success);
        ++oldSourceCompletions;
      });
  assert(oldSourceWorker.Start());
  auto oldSourceInput = MakeInput(12);
  oldSourceInput.completionToken = 13;
  assert(oldSourceWorker.Submit(std::move(oldSourceInput)));
  assert(WaitUntil([&] { return oldSourceCompletions.load() == 1; }));
  oldSourceWorker.Stop();
  oldSourceWorker.WaitForRetirement();
  assert(oldSourceDeliveries.load() == 0);
  assert(oldSourceWorker.GetStatistics().outputDroppedAge == 1);

  // A processor may consume an input without producing output because the
  // decoder/encoder is buffering. That is successful processing, not a lost
  // completion request.
  class BufferedProcessor final : public AudioTranscodeProcessor {
  public:
    bool Initialize() override { return true; }
    bool Process(const AudioTranscodeInput&, std::vector<AudioTranscodeOutput>& output) override {
      output.clear();
      return true;
    }
    void Cleanup() override {}
  };
  std::atomic<int> bufferedCompletions{0};
  std::atomic<bool> bufferedSuccess{false};
  AudioTranscodeWorker bufferedWorker(
      std::make_unique<BufferedProcessor>(),
      [](AudioTranscodeOutput&&) { return true; }, bounded,
      [&](uint64_t token, bool success) {
        assert(token == 12);
        ++bufferedCompletions;
        bufferedSuccess.store(success, std::memory_order_release);
      });
  assert(bufferedWorker.Start());
  auto bufferedInput = MakeInput(11);
  bufferedInput.completionToken = 12;
  assert(bufferedWorker.Submit(std::move(bufferedInput)));
  assert(WaitUntil([&] { return bufferedCompletions.load() == 1; }));
  bufferedWorker.Stop();
  bufferedWorker.WaitForRetirement();
  assert(bufferedSuccess.load(std::memory_order_acquire));
  return 0;
}
