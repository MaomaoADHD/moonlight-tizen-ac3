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
  std::thread::id initialize;
  std::thread::id process;
  std::thread::id cleanup;
  std::thread::id delivery;
  std::atomic<int> processed{0};
  std::atomic<int> delivered{0};
};

class FakeProcessor final : public AudioTranscodeProcessor {
public:
  explicit FakeProcessor(std::shared_ptr<ThreadOwnership> state) : state_(std::move(state)) {}
  bool Initialize() override {
    state_->initialize = std::this_thread::get_id();
    return true;
  }
  bool Process(const AudioTranscodeInput& input,
               std::vector<AudioTranscodeOutput>& output) override {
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

  AudioTranscodeWorker worker(
      std::make_unique<FakeProcessor>(state),
      [state](AudioTranscodeOutput&&) {
        state->delivery = std::this_thread::get_id();
        ++state->delivered;
        std::this_thread::sleep_for(8ms);
        return true;
      }, limits);

  assert(worker.Start());
  for (int i = 0; i < 40; ++i) {
    worker.Submit(MakeInput(i));
    std::this_thread::sleep_for(1ms);
  }
  std::this_thread::sleep_for(150ms);
  worker.Stop();

  const auto stats = worker.GetStatistics();
  assert(state->initialize != std::thread::id{});
  assert(state->initialize == state->process);
  assert(state->initialize == state->cleanup);
  assert(state->delivery != std::thread::id{});
  assert(state->delivery != state->initialize);
  assert(stats.inputAccepted > 0);
  assert(stats.inputDroppedCapacity + stats.inputDroppedAge > 0);
  assert(stats.outputProduced > 0);
  assert(stats.outputDelivered > 0);
  assert(stats.outputDroppedCapacity + stats.outputDroppedAge > 0);
  assert(stats.inputAccepted >= stats.inputDroppedCapacity);
  assert(state->processed > 0);
  assert(state->delivered > 0);

  // The worker is single-use: restarting would reuse a cleaned processor.
  assert(!worker.Start());
  return 0;
}
