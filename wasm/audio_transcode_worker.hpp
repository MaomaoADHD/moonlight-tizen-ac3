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

// Isolated transport types for the future Opus -> Dolby worker. These types
// deliberately contain no EMSS or FFmpeg objects.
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

// Implementations are called exclusively from the processing worker thread.
// A production adapter will own OpusDolbyTranscoder behind this interface.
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

  // Starts both threads and waits until processor initialization completes.
  bool Start();
  // Stops admission, discards queued work, and joins both threads.
  void Stop();
  // Takes ownership of the packet data. Never blocks waiting for queue space.
  bool Submit(AudioTranscodeInput input);
  Statistics GetStatistics() const;

private:
  void ProcessingThread();
  void DeliveryThread();
  void PublishOutput(AudioTranscodeOutput&& output);

  std::unique_ptr<AudioTranscodeProcessor> m_Processor;
  Delivery m_Delivery;
  Limits m_Limits;

  mutable std::mutex m_InputMutex;
  std::condition_variable m_InputChanged;
  std::deque<AudioTranscodeInput> m_InputQueue;
  bool m_Accepting = false;
  std::atomic<bool> m_StopRequested{false};

  mutable std::mutex m_OutputMutex;
  std::condition_variable m_OutputChanged;
  std::deque<AudioTranscodeOutput> m_OutputQueue;
  int64_t m_OutputQueuedDurationUs = 0;
  bool m_ProcessingFinished = false;

  mutable std::mutex m_StateMutex;
  std::condition_variable m_StateChanged;
  bool m_Started = false;
  bool m_EverStarted = false;
  bool m_InitializationComplete = false;
  bool m_InitializationSucceeded = false;

  mutable std::mutex m_StatisticsMutex;
  Statistics m_Statistics;

  std::thread m_ProcessingThread;
  std::thread m_DeliveryThread;
};
