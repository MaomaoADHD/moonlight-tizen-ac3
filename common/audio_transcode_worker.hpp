#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

// GCC/Clang's compile-time atomic capability builtin is available in both
// the C++14 native WMP toolchain and the C++17 WASM toolchain.
static_assert(__atomic_always_lock_free(sizeof(uint32_t), 0),
    "Audio transcode utilization snapshots require lock-free 32-bit atomics");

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

  struct Limits {
    // The session age budget is the sole capacity policy. The packet cap is
    // derived from the negotiated input packet duration for this session.
    std::chrono::microseconds inputMaxAge{};
    std::chrono::microseconds inputPacketDuration{};

    size_t MaxPendingPackets() const {
      const auto ageUs = inputMaxAge.count();
      const auto packetUs = inputPacketDuration.count();
      if (ageUs <= 0 || packetUs <= 0) return 0;
      return static_cast<size_t>((ageUs + packetUs - 1) / packetUs);
    }
  };

  struct Statistics {
    uint64_t inputAccepted = 0;
    uint64_t inputProcessed = 0;
    uint64_t inputDroppedCapacity = 0;
    uint64_t inputDroppedAge = 0;
    uint64_t outputProduced = 0;
    uint64_t outputDelivered = 0;
    uint64_t outputDroppedAge = 0;
    uint64_t outputDroppedGeneration = 0;
    uint64_t deliveryFailures = 0;
    uint64_t processingFailures = 0;
    uint64_t generationResets = 0;
    uint64_t generationResetFailures = 0;
    uint64_t totalInputAgeAtProcessStartUs = 0;
    uint64_t maxInputAgeAtProcessStartUs = 0;
    uint64_t totalProcessDurationUs = 0;
    uint64_t maxProcessDurationUs = 0;
    uint64_t totalOutputAgeAtDeliveryStartUs = 0;
    uint64_t maxOutputAgeAtDeliveryStartUs = 0;
    uint64_t totalDeliveryDurationUs = 0;
    uint64_t maxDeliveryDurationUs = 0;
    uint64_t totalInputToDeliveryCompleteUs = 0;
    uint64_t maxInputToDeliveryCompleteUs = 0;
  };

  using Retirement = std::function<void(const Statistics&)>;

  AudioTranscodeWorker(std::unique_ptr<AudioTranscodeProcessor> processor,
                      Delivery delivery, Limits limits,
                      Completion completion = {},
                      Retirement retirement = {});
  ~AudioTranscodeWorker();

  AudioTranscodeWorker(const AudioTranscodeWorker&) = delete;
  AudioTranscodeWorker& operator=(const AudioTranscodeWorker&) = delete;

  bool Start();

  // Immediately stops accepting input and invalidates future delivery.
  // Pending completion tokens are failed exactly once. Does not wait for an
  // in-flight Process() or delivery callback. The detached worker retains its
  // state and destroys the processor on its owner thread after it returns.
  void Stop();

  // Test/coordination barrier. Unlike Stop(), this waits for worker exit.
  void WaitForRetirement();

  // Every non-zero completionToken passed to Submit() is completed exactly
  // once: true when its input is processed and all output is delivered (or
  // processing succeeds without output), false when rejected, dropped,
  // processing fails, output expires, delivery fails, or the worker stops.
  bool Submit(AudioTranscodeInput input);
  Statistics GetStatistics() const;
  // Percentage of the session age budget represented by the oldest queued or
  // currently processing input. Returns zero when FFmpeg has no pending work.
  int GetBufferUtilizationPercent() const;

private:
  struct State {
    State(std::unique_ptr<AudioTranscodeProcessor> processorValue,
          Delivery deliveryValue, Limits limitsValue,
          Completion completionValue, Retirement retirementValue)
        : processor(std::move(processorValue)),
          delivery(std::move(deliveryValue)), limits(limitsValue),
          completion(std::move(completionValue)),
          retirement(std::move(retirementValue)) {}

    mutable std::mutex mutex;
    std::condition_variable changed;
    std::deque<AudioTranscodeInput> inputQueue;
    std::unique_ptr<AudioTranscodeProcessor> processor;
    Delivery delivery;
    Limits limits;
    Completion completion;
    Retirement retirement;
    Statistics statistics;
    bool activeInput = false;
    Clock::time_point activeInputArrivedAt{};
    // Lock-free millisecond timestamp of the oldest queued/active input; 0 means idle.
    std::atomic<uint32_t> oldestPendingArrivalMs{0};
    bool started = false;
    bool accepting = false;
    bool stopRequested = false;
    bool deliveryValid = false;
    bool initializationComplete = false;
    bool initializationSucceeded = false;
    bool workerExited = false;
  };

  // Caller holds State::mutex. Publishes only a compact timestamp; readers never lock the worker.
  static void PublishPendingWorkSnapshotLocked(const std::shared_ptr<State>& state);
  static void ProcessingThread(std::shared_ptr<State> state);
  static void Complete(const std::shared_ptr<State>& state,
                       uint64_t token, bool success);

  std::shared_ptr<State> m_State;
};
