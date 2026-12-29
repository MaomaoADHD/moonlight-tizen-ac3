#include "audio_transcode_worker.hpp"

#include <cassert>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

struct ProcessorState {
  std::thread::id initializeThread;
  std::thread::id processThread;
  std::thread::id cleanupThread;
  int processed = 0;
};

class FakeProcessor final : public AudioTranscodeProcessor {
public:
  explicit FakeProcessor(std::shared_ptr<ProcessorState> state)
      : state_(std::move(state)) {}
  bool Initialize() override {
    state_->initializeThread = std::this_thread::get_id();
    return true;
  }
  bool Process(const AudioTranscodeInput& input,
               std::vector<AudioTranscodeOutput>& output) override {
    state_->processThread = std::this_thread::get_id();
    ++state_->processed;
    AudioTranscodeOutput packet;
    packet.data = input.data;
    packet.ptsUs = input.ptsUs;
    packet.durationUs = 20000;
    packet.sessionId = input.sessionId;
    packet.generation = input.generation;
    output.push_back(std::move(packet));
    return true;
  }
  void Cleanup() override {
    state_->cleanupThread = std::this_thread::get_id();
  }
private:
  std::shared_ptr<ProcessorState> state_;
};

int main() {
  auto state = std::make_shared<ProcessorState>();
  int delivered = 0;
  AudioTranscodeWorker::Statistics retired{};
  int retirementCalls = 0;
  AudioTranscodeWorker worker(
      std::make_unique<FakeProcessor>(state),
      [&](AudioTranscodeOutput&& packet) {
        assert(packet.data.size() == 1);
        ++delivered;
        return true;
      },
      {},
      [&](const AudioTranscodeWorker::Statistics& stats) {
        retired = stats;
        ++retirementCalls;
      });

  assert(worker.Start());
  assert(state->initializeThread == std::this_thread::get_id());

  for (int i = 0; i < 10; ++i) {
    AudioTranscodeInput input;
    input.data = {static_cast<uint8_t>(i)};
    input.ptsUs = i * 20000LL;
    input.sessionId = 7;
    input.generation = 1;
    assert(worker.Submit(std::move(input)));
    // Submit is synchronous: delivery has completed before it returns.
    assert(delivered == i + 1);
  }

  const auto stats = worker.GetStatistics();
  assert(stats.inputProcessed == 10);
  assert(stats.outputProduced == 10);
  assert(stats.outputDelivered == 10);
  assert(stats.processingFailures == 0);
  assert(stats.deliveryFailures == 0);
  assert(state->processed == 10);
  assert(state->processThread == std::this_thread::get_id());

  worker.Stop();
  worker.WaitForRetirement();
  assert(retirementCalls == 1);
  assert(retired.inputProcessed == 10);
  assert(state->cleanupThread == std::this_thread::get_id());
  assert(!worker.Start());
  return 0;
}
