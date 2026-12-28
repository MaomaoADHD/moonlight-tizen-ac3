#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct AudioTranscodeInput {
  std::vector<uint8_t> data;
  int64_t ptsUs = 0;
  uint64_t sessionId = 0;
  uint64_t generation = 0;
  std::chrono::steady_clock::time_point arrivedAt{};
};

struct AudioTranscodeOutput {
  std::vector<uint8_t> data;
  int64_t ptsUs = 0;
  int64_t durationUs = 0;
  uint64_t sessionId = 0;
  uint64_t generation = 0;
  std::chrono::steady_clock::time_point producedAt{};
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

  struct Limits {
    size_t inputMaxPackets = 5;
    std::chrono::microseconds inputMaxAge{100000};
    size_t outputMaxPackets = 16;
    std::chrono::microseconds outputMaxDuration{100000};
    std::chrono::microseconds outputMaxAge{100000};
  };

  struct Statistics {
    uint64_t inputAccepted = 0;
    uint64_t inputDroppedCapacity = 0;
    uint64_t inputDroppedAge = 0;
    uint64_t outputProduced = 0;
    uint64_t outputDroppedCapacity = 0;
    uint64_t outputDroppedAge = 0;
    uint64_t outputDelivered = 0;
    uint64_t deliveryFailures = 0;
    uint64_t processingFailures = 0;
  };

  AudioTranscodeWorker(std::unique_ptr<AudioTranscodeProcessor> processor,
                      Delivery delivery);
  AudioTranscodeWorker(std::unique_ptr<AudioTranscodeProcessor> processor,
                      Delivery delivery, Limits limits);
  ~AudioTranscodeWorker();

  AudioTranscodeWorker(const AudioTranscodeWorker&) = delete;
  AudioTranscodeWorker& operator=(const AudioTranscodeWorker&) = delete;

  bool Start();
  // Invalidates delivery immediately and joins only the FFmpeg owner thread.
  // An already-running delivery callback retains its shared state until return.
  void Stop();
  // Optional blocking barrier for callers/tests that must observe callback retirement.
  void WaitForDeliveryRetirement();
  bool Submit(AudioTranscodeInput input);
  Statistics GetStatistics() const;

private:
  struct StatisticsState {
    mutable std::mutex mutex;
    Statistics value;
  };

  struct DeliveryState {
    explicit DeliveryState(Delivery callback, Limits queueLimits,
                           std::shared_ptr<StatisticsState> counters)
        : delivery(std::move(callback)), limits(queueLimits),
          statistics(std::move(counters)) {}
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<AudioTranscodeOutput> queue;
    int64_t queuedDurationUs = 0;
    bool invalidated = false;
    bool processingFinished = false;
    bool deliveryExited = true;
    Delivery delivery;
    Limits limits;
    std::shared_ptr<StatisticsState> statistics;
  };

  void ProcessingThread();
  static void DeliveryThread(std::shared_ptr<DeliveryState> state);
  void PublishOutput(AudioTranscodeOutput&& output);

  std::unique_ptr<AudioTranscodeProcessor> m_Processor;
  Limits m_Limits;
  std::shared_ptr<DeliveryState> m_DeliveryState;
  std::shared_ptr<StatisticsState> m_Statistics;

  mutable std::mutex m_InputMutex;
  std::condition_variable m_InputChanged;
  std::deque<AudioTranscodeInput> m_InputQueue;
  bool m_Accepting = false;
  std::atomic<bool> m_StopRequested{false};

  mutable std::mutex m_StateMutex;
  std::condition_variable m_StateChanged;
  bool m_EverStarted = false;
  bool m_InitializationComplete = false;
  bool m_InitializationSucceeded = false;

  std::thread m_ProcessingThread;
};
