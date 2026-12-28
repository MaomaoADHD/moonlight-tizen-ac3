#include "audio_transcode_worker.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

struct ThreadOwnership {
  std::thread::id initialize, process, cleanup, destroy, delivery;
  std::atomic<int> processed{0}, delivered{0};
};

class FakeProcessor final : public AudioTranscodeProcessor {
public:
  explicit FakeProcessor(std::shared_ptr<ThreadOwnership> state) : state_(std::move(state)) {}
  ~FakeProcessor() override { state_->destroy = std::this_thread::get_id(); }
  bool Initialize() override { state_->initialize = std::this_thread::get_id(); return true; }
  bool Process(const AudioTranscodeInput& input, std::vector<AudioTranscodeOutput>& output) override {
    state_->process = std::this_thread::get_id();
    ++state_->processed;
    std::this_thread::sleep_for(4ms);
    AudioTranscodeOutput packet;
    packet.data = input.data;
    packet.ptsUs = input.ptsUs;
    packet.durationUs = 32000;
    output.push_back(std::move(packet));
    return true;
  }
  void Cleanup() override { state_->cleanup = std::this_thread::get_id(); }
private:
  std::shared_ptr<ThreadOwnership> state_;
};

static AudioTranscodeInput MakeInput(int value) {
  AudioTranscodeInput input;
  input.data = {static_cast<uint8_t>(value)};
  input.ptsUs = value * 20000LL;
  input.arrivedAt = AudioTranscodeWorker::Clock::now();
  return input;
}

int main() {
  auto state = std::make_shared<ThreadOwnership>();
  AudioTranscodeWorker::Limits limits;
  limits.inputMaxPackets = 2;
  limits.inputMaxAge = 100ms;
  limits.outputMaxPackets = 2;
  limits.outputMaxDuration = 64000us;
  limits.outputMaxAge = 100ms;
  AudioTranscodeWorker worker(std::make_unique<FakeProcessor>(state),
      [state](AudioTranscodeOutput&&) {
        state->delivery = std::this_thread::get_id();
        ++state->delivered;
        std::this_thread::sleep_for(8ms);
        return true;
      }, limits);
  assert(worker.Start());
  for (int i = 0; i < 40; ++i) { worker.Submit(MakeInput(i)); std::this_thread::sleep_for(1ms); }
  std::this_thread::sleep_for(150ms);
  worker.Stop();
  const auto stats = worker.GetStatistics();
  assert(state->initialize != std::thread::id{});
  assert(state->initialize == state->process && state->initialize == state->cleanup);
  assert(state->initialize == state->destroy);
  assert(state->delivery != std::thread::id{} && state->delivery != state->initialize);
  assert(stats.inputAccepted > 0);
  assert(stats.inputDroppedCapacity + stats.inputDroppedAge > 0);
  assert(stats.outputProduced > 0 && stats.outputDelivered > 0);
  assert(stats.outputDroppedCapacity + stats.outputDroppedAge > 0);
  assert(state->processed > 0 && state->delivered > 0);
  assert(!worker.Start());

  // A real delivery thread remains alive in its callback while Stop returns.
  auto blockedState = std::make_shared<ThreadOwnership>();
  std::atomic<bool> entered{false}, release{false};
  auto callbackResource = std::make_shared<int>(7);
  std::weak_ptr<int> weakResource = callbackResource;
  auto blocked = std::make_unique<AudioTranscodeWorker>(std::make_unique<FakeProcessor>(blockedState),
      [&, keepAlive = callbackResource](AudioTranscodeOutput&&) {
        (void)keepAlive;
        entered.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        ++blockedState->delivered;
        return true;
      }, limits);
  callbackResource.reset();
  assert(blocked->Start());
  assert(blocked->Submit(MakeInput(1)));
  const auto deadline = AudioTranscodeWorker::Clock::now() + 2s;
  while (!entered.load(std::memory_order_acquire) && AudioTranscodeWorker::Clock::now() < deadline)
    std::this_thread::yield();
  assert(entered.load(std::memory_order_acquire));
  const auto before = AudioTranscodeWorker::Clock::now();
  blocked->Stop();
  assert(AudioTranscodeWorker::Clock::now() - before < 250ms);
  assert(!weakResource.expired());
  assert(blockedState->initialize == blockedState->cleanup);
  assert(blockedState->initialize == blockedState->destroy);
  blocked.reset();
  assert(!weakResource.expired());
  release.store(true, std::memory_order_release);
  const auto retireDeadline = AudioTranscodeWorker::Clock::now() + 2s;
  while (!weakResource.expired() && AudioTranscodeWorker::Clock::now() < retireDeadline)
    std::this_thread::yield();
  assert(weakResource.expired());
  assert(blockedState->delivered == 1);
  return 0;
}
