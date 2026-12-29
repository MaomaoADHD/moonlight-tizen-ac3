#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

struct AudioTranscodeInput {
  std::vector<uint8_t> data;
  int64_t ptsUs = 0;
  int32_t sessionId = 0;
  uint64_t generation = 0;
  uint64_t completionToken = 0;
  std::chrono::steady_clock::time_point arrivedAt{};
  bool collectStats = false;
};

struct AudioTranscodeOutput {
  std::vector<uint8_t> data;
  int64_t ptsUs = 0;
  int64_t durationUs = 0;
  int32_t sessionId = 0;
  uint64_t generation = 0;
  std::chrono::steady_clock::time_point producedAt{};
  // Oldest input packet represented by this output. FFmpeg may buffer samples
  // across Process() calls, so output age is not always the current input age.
  std::chrono::steady_clock::time_point sourceArrivedAt{};
};

class AudioTranscodeProcessor {
public:
  virtual ~AudioTranscodeProcessor() = default;
  virtual bool Initialize() = 0;
  virtual bool Process(const AudioTranscodeInput& input,
                       std::vector<AudioTranscodeOutput>& output) = 0;
  virtual void Cleanup() = 0;
};

class AudioTranscodeWorker {
public:
  using Clock = std::chrono::steady_clock;
  using Delivery = std::function<bool(AudioTranscodeOutput&&)>;
  using Completion = std::function<void(uint64_t, bool)>;

  struct Statistics {
    uint64_t inputProcessed = 0;
    uint64_t outputProduced = 0;
    uint64_t outputDelivered = 0;
    uint64_t deliveryFailures = 0;
    uint64_t processingFailures = 0;
    uint64_t generationResets = 0;
    uint64_t generationResetFailures = 0;
    uint64_t totalProcessDurationUs = 0;
    uint64_t maxProcessDurationUs = 0;
    uint64_t totalDeliveryDurationUs = 0;
    uint64_t maxDeliveryDurationUs = 0;
  };

  using Retirement = std::function<void(const Statistics&)>;

  AudioTranscodeWorker(std::unique_ptr<AudioTranscodeProcessor> processor,
                      Delivery delivery, Completion completion = {},
                      Retirement retirement = {});
  ~AudioTranscodeWorker();

  AudioTranscodeWorker(const AudioTranscodeWorker&) = delete;
  AudioTranscodeWorker& operator=(const AudioTranscodeWorker&) = delete;

  bool Start();

  // Stops accepting input, waits for an in-flight synchronous Process/Delivery,
  // then cleans up the processor.
  void Stop();
  void WaitForRetirement();

  // Processing and delivery run synchronously in the Submit() caller.
  bool Submit(AudioTranscodeInput input);
  Statistics GetStatistics() const;

private:
  struct State {
    State(std::unique_ptr<AudioTranscodeProcessor> processorValue,
          Delivery deliveryValue, Completion completionValue,
          Retirement retirementValue)
        : processor(std::move(processorValue)),
          delivery(std::move(deliveryValue)),
          completion(std::move(completionValue)),
          retirement(std::move(retirementValue)) {}

    mutable std::mutex mutex;
    std::condition_variable changed;
    std::unique_ptr<AudioTranscodeProcessor> processor;
    Delivery delivery;
    Completion completion;
    Retirement retirement;
    Statistics statistics;
    bool started = false;
    bool accepting = false;
    bool processing = false;
    bool retired = false;
    bool haveGeneration = false;
    int32_t activeSessionId = 0;
    uint64_t activeGeneration = 0;
  };

  static void Complete(const std::shared_ptr<State>& state,
                       uint64_t token, bool success);

  std::shared_ptr<State> m_State;
};
