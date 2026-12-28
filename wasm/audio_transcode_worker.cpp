#include "audio_transcode_worker.hpp"

#include <algorithm>
#include <utility>
#include <vector>

AudioTranscodeWorker::AudioTranscodeWorker(
    std::unique_ptr<AudioTranscodeProcessor> processor, Delivery delivery,
    Limits limits, Completion completion, Retirement retirement) {
  if (limits.inputMaxAge.count() < 0) {
    limits.inputMaxAge = std::chrono::microseconds::zero();
  }
  if (limits.inputPacketDuration.count() < 0) {
    limits.inputPacketDuration = std::chrono::microseconds::zero();
  }
  m_State = std::make_shared<State>(
      std::move(processor), std::move(delivery), limits,
      std::move(completion), std::move(retirement));
}

AudioTranscodeWorker::~AudioTranscodeWorker() {
  Stop();
}

void AudioTranscodeWorker::Complete(
    const std::shared_ptr<State>& state, uint64_t token, bool success) {
  if (token != 0 && state->completion) {
    state->completion(token, success);
  }
}

bool AudioTranscodeWorker::Start() {
  auto state = m_State;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->started || !state->processor || !state->delivery) return false;
    state->started = true;
    state->accepting = true;
    state->deliveryValid = true;
  }

  // The thread captures all state it needs. It does not dereference this
  // worker object, so Stop()/destruction can return during an active call.
  std::thread([state] { ProcessingThread(state); }).detach();

  std::unique_lock<std::mutex> lock(state->mutex);
  state->changed.wait(lock, [&] { return state->initializationComplete; });
  const bool initialized = state->initializationSucceeded;
  lock.unlock();
  if (!initialized) Stop();
  return initialized;
}

void AudioTranscodeWorker::PublishPendingWorkSnapshotLocked(
    const std::shared_ptr<State>& state) {
  auto oldestArrivedAt = Clock::time_point::max();
  if (state->activeInputArrivedAt.time_since_epoch().count() != 0) {
    oldestArrivedAt = state->activeInputArrivedAt;
  }
  // inputQueue is FIFO, so only its head can precede later queued inputs.
  if (!state->inputQueue.empty() &&
      state->inputQueue.front().arrivedAt < oldestArrivedAt) {
    oldestArrivedAt = state->inputQueue.front().arrivedAt;
  }

  if (oldestArrivedAt == Clock::time_point::max()) {
    state->oldestPendingArrivalMs.store(0, std::memory_order_release);
    return;
  }

  // A 32-bit millisecond tick is lock-free on the 32-bit WASM target. Unsigned
  // subtraction in the reader naturally handles wraparound for session lifetimes.
  uint32_t arrivalMs = static_cast<uint32_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          oldestArrivedAt.time_since_epoch()).count());
  if (arrivalMs == 0) arrivalMs = 1; // Reserve zero for the idle state.
  state->oldestPendingArrivalMs.store(arrivalMs, std::memory_order_release);
}

void AudioTranscodeWorker::Stop() {
  auto state = m_State;
  if (!state) return;

  std::vector<uint64_t> cancelledTokens;
  Completion completion;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->accepting = false;
    state->stopRequested = true;
    state->deliveryValid = false;
    completion = state->completion;
    for (const auto& input : state->inputQueue) {
      if (input.completionToken != 0) {
        cancelledTokens.push_back(input.completionToken);
      }
    }
    state->inputQueue.clear();
    PublishPendingWorkSnapshotLocked(state);
  }
  state->changed.notify_all();

  // Completion may dispatch to JS. Never invoke it while holding worker mutex.
  if (completion) {
    for (uint64_t token : cancelledTokens) completion(token, false);
  }
}

void AudioTranscodeWorker::WaitForRetirement() {
  auto state = m_State;
  if (!state) return;
  std::unique_lock<std::mutex> lock(state->mutex);
  state->changed.wait(lock, [&] { return state->workerExited; });
}

bool AudioTranscodeWorker::Submit(AudioTranscodeInput input) {
  auto state = m_State;
  if (input.arrivedAt.time_since_epoch().count() == 0) {
    input.arrivedAt = Clock::now();
  }

  const uint64_t token = input.completionToken;
  bool accepted = false;
  std::vector<uint64_t> evictedTokens;
  Completion completion;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    const auto now = Clock::now();
    completion = state->completion;
    if (state->accepting && !state->stopRequested &&
        !input.data.empty()) {
      if (now - input.arrivedAt >= state->limits.inputMaxAge) {
        ++state->statistics.inputDroppedAge;
      } else {
        // Expire old pending Opus first. Never wait for FFmpeg or EMSS here.
        while (!state->inputQueue.empty() &&
               now - state->inputQueue.front().arrivedAt >= state->limits.inputMaxAge) {
          if (state->inputQueue.front().completionToken != 0) {
            evictedTokens.push_back(state->inputQueue.front().completionToken);
          }
          state->inputQueue.pop_front();
          ++state->statistics.inputDroppedAge;
        }

        // The memory cap is derived from this session's age budget and
        // negotiated packet duration. Count the in-flight packet as well.
        const size_t maxPendingPackets = state->limits.MaxPendingPackets();
        size_t pendingPackets =
            state->inputQueue.size() + (state->activeInput ? 1u : 0u);
        while (pendingPackets >= maxPendingPackets &&
               !state->inputQueue.empty()) {
          if (state->inputQueue.front().completionToken != 0) {
            evictedTokens.push_back(state->inputQueue.front().completionToken);
          }
          state->inputQueue.pop_front();
          ++state->statistics.inputDroppedCapacity;
          pendingPackets =
              state->inputQueue.size() + (state->activeInput ? 1u : 0u);
        }

        if (pendingPackets >= maxPendingPackets) {
          ++state->statistics.inputDroppedCapacity;
        } else {
          state->inputQueue.push_back(std::move(input));
          ++state->statistics.inputAccepted;
          accepted = true;
        }
        PublishPendingWorkSnapshotLocked(state);
      }
    }
  }

  if (completion) {
    for (uint64_t evicted : evictedTokens) completion(evicted, false);
    if (!accepted && token != 0) completion(token, false);
  }
  if (accepted) state->changed.notify_one();
  return accepted;
}

AudioTranscodeWorker::Statistics AudioTranscodeWorker::GetStatistics() const {
  auto state = m_State;
  std::lock_guard<std::mutex> lock(state->mutex);
  return state->statistics;
}

int AudioTranscodeWorker::GetBufferUtilizationPercent() const {
  auto state = m_State;
  if (!state) return -1;

  const auto budgetUs = state->limits.inputMaxAge.count();
  if (budgetUs <= 0) return -1;

  // This is the only read-side operation: no worker mutex, queue traversal,
  // packet-duration estimate, or retained age from a previous output.
  const uint32_t arrivalMs =
      state->oldestPendingArrivalMs.load(std::memory_order_acquire);
  if (arrivalMs == 0) return 0;

  const uint32_t nowMs = static_cast<uint32_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          Clock::now().time_since_epoch()).count());
  const uint32_t ageMs = nowMs - arrivalMs;
  const uint64_t ageUs = static_cast<uint64_t>(ageMs) * 1000u;
  const uint64_t percent =
      (ageUs * 100u + static_cast<uint64_t>(budgetUs) - 1u) /
      static_cast<uint64_t>(budgetUs);
  return static_cast<int>(std::min<uint64_t>(100u, percent));
}

void AudioTranscodeWorker::ProcessingThread(std::shared_ptr<State> state) {
  // Transfer processor ownership to this thread before any FFmpeg operation.
  auto processor = std::move(state->processor);
  bool processorReady = processor && processor->Initialize();
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->initializationSucceeded = processorReady;
    state->initializationComplete = true;
  }
  state->changed.notify_all();

  bool haveGeneration = false;
  int32_t activeSessionId = 0;
  uint64_t activeGeneration = 0;

  if (processorReady) {
    for (;;) {
      AudioTranscodeInput input;
      {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->changed.wait(lock, [&] {
          return state->stopRequested || !state->inputQueue.empty();
        });
        if (state->stopRequested) break;
        input = std::move(state->inputQueue.front());
        state->inputQueue.pop_front();
        state->activeInput = true;
        state->activeInputArrivedAt = input.arrivedAt;
        PublishPendingWorkSnapshotLocked(state);
      }

      struct ActiveInputGuard {
        std::shared_ptr<State> state;
        ~ActiveInputGuard() {
          std::lock_guard<std::mutex> lock(state->mutex);
          state->activeInput = false;
          state->activeInputArrivedAt = Clock::time_point{};
          AudioTranscodeWorker::PublishPendingWorkSnapshotLocked(state);
        }
      } activeInputGuard{state};

      // Recheck age at dequeue before doing any generation-reset work.
      if (Clock::now() - input.arrivedAt >= state->limits.inputMaxAge) {
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          ++state->statistics.inputDroppedAge;
        }
        Complete(state, input.completionToken, false);
        continue;
      }

      // A new track generation must never inherit decoder/encoder delay or
      // PCM retained by the previous session. Reset is performed only here,
      // on the FFmpeg owner thread, before processing the first new packet.
      const bool generationChanged = haveGeneration &&
          (input.sessionId != activeSessionId ||
           input.generation != activeGeneration);
      if (generationChanged || !processorReady) {
        processor->Cleanup();
        processorReady = processor->Initialize();
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          if (processorReady) {
            ++state->statistics.generationResets;
          } else {
            ++state->statistics.generationResetFailures;
          }
        }
        if (!processorReady) {
          Complete(state, input.completionToken, false);
          continue;
        }
        haveGeneration = false;
      }

      if (!haveGeneration) {
        activeSessionId = input.sessionId;
        activeGeneration = input.generation;
        haveGeneration = true;
      }

      // Measure and enforce the budget again after a possible FFmpeg reset.
      // Reset/initialization itself must not make an already stale packet enter
      // the decoder.
      const auto processStart = Clock::now();
      const auto inputAgeAtProcessStart =
          std::chrono::duration_cast<std::chrono::microseconds>(
              processStart - input.arrivedAt).count();
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        const uint64_t age = inputAgeAtProcessStart > 0
            ? static_cast<uint64_t>(inputAgeAtProcessStart) : 0;
        state->statistics.totalInputAgeAtProcessStartUs += age;
        state->statistics.maxInputAgeAtProcessStartUs =
            std::max(state->statistics.maxInputAgeAtProcessStartUs, age);
      }
      if (processStart - input.arrivedAt >= state->limits.inputMaxAge) {
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          ++state->statistics.inputDroppedAge;
        }
        Complete(state, input.completionToken, false);
        continue;
      }

      std::vector<AudioTranscodeOutput> output;
      const bool processed = processor->Process(input, output);
      const auto processEnd = Clock::now();
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        // FFmpeg processing latency ends here. Clear the active timestamp
        // before synchronous delivery so EMSS append time is not measured.
        state->activeInputArrivedAt = Clock::time_point{};
        PublishPendingWorkSnapshotLocked(state);
      }
      const auto processDuration =
          std::chrono::duration_cast<std::chrono::microseconds>(
              processEnd - processStart).count();
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        const uint64_t duration = processDuration > 0
            ? static_cast<uint64_t>(processDuration) : 0;
        state->statistics.totalProcessDurationUs += duration;
        state->statistics.maxProcessDurationUs =
            std::max(state->statistics.maxProcessDurationUs, duration);
        ++state->statistics.inputProcessed;
        if (!processed) ++state->statistics.processingFailures;
      }
      if (!processed) {
        Complete(state, input.completionToken, false);
        continue;
      }

      // No output queue and no delivery thread: deliver every access unit
      // synchronously on the FFmpeg-owner thread. A successful decode that
      // produces no output still completes its request (e.g. decoder delay).
      bool allOutputDelivered = true;
      for (auto& packet : output) {
        if (packet.data.empty() || packet.durationUs <= 0) continue;

        {
          std::lock_guard<std::mutex> lock(state->mutex);
          ++state->statistics.outputProduced;
        }

        // The input age budget covers the whole input->process->delivery path.
        // Never start an EMSS append for a result whose source packet is stale.
        const auto deliveryStart = Clock::now();
        const auto sourceArrivedAt =
            packet.sourceArrivedAt.time_since_epoch().count() != 0
                ? packet.sourceArrivedAt : input.arrivedAt;
        const auto outputAge =
            std::chrono::duration_cast<std::chrono::microseconds>(
                deliveryStart - sourceArrivedAt).count();
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          const uint64_t age = outputAge > 0
              ? static_cast<uint64_t>(outputAge) : 0;
          state->statistics.totalOutputAgeAtDeliveryStartUs += age;
          state->statistics.maxOutputAgeAtDeliveryStartUs =
              std::max(state->statistics.maxOutputAgeAtDeliveryStartUs, age);
          state->lastOutputAgeAtDeliveryStartUs = age;
        }
        if (deliveryStart - sourceArrivedAt >= state->limits.inputMaxAge) {
          {
            std::lock_guard<std::mutex> lock(state->mutex);
            ++state->statistics.outputDroppedAge;
          }
          allOutputDelivered = false;
          break;
        }

        if (packet.sessionId != input.sessionId ||
            packet.generation != input.generation) {
          {
            std::lock_guard<std::mutex> lock(state->mutex);
            ++state->statistics.outputDroppedGeneration;
          }
          allOutputDelivered = false;
          break;
        }

        if (packet.producedAt.time_since_epoch().count() == 0) {
          packet.producedAt = Clock::now();
        }

        Delivery delivery;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          if (!state->deliveryValid || state->stopRequested) {
            allOutputDelivered = false;
            break;
          }

          // This is the delivery admission point. If Stop() wins the mutex
          // first, no new callback starts. Otherwise this call is in flight.
          delivery = state->delivery;
        }

        const bool delivered = delivery(std::move(packet));
        const auto deliveryEnd = Clock::now();
        const auto deliveryDuration =
            std::chrono::duration_cast<std::chrono::microseconds>(
                deliveryEnd - deliveryStart).count();
        const auto inputToDeliveryComplete =
            std::chrono::duration_cast<std::chrono::microseconds>(
                deliveryEnd - sourceArrivedAt).count();
        if (!delivered) allOutputDelivered = false;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          const uint64_t duration = deliveryDuration > 0
              ? static_cast<uint64_t>(deliveryDuration) : 0;
          const uint64_t endToEnd = inputToDeliveryComplete > 0
              ? static_cast<uint64_t>(inputToDeliveryComplete) : 0;
          state->statistics.totalDeliveryDurationUs += duration;
          state->statistics.maxDeliveryDurationUs =
              std::max(state->statistics.maxDeliveryDurationUs, duration);
          state->statistics.totalInputToDeliveryCompleteUs += endToEnd;
          state->statistics.maxInputToDeliveryCompleteUs =
              std::max(state->statistics.maxInputToDeliveryCompleteUs, endToEnd);
          if (delivered) {
            ++state->statistics.outputDelivered;
          } else {
            ++state->statistics.deliveryFailures;
          }
        }
        if (!delivered) break;
      }

      Complete(state, input.completionToken, allOutputDelivered);
    }
  }

  // Cleanup and processor destruction are exclusively performed here,
  // on the same thread that initialized and processed FFmpeg.
  if (processor) {
    processor->Cleanup();
    processor.reset();
  }

  Statistics finalStatistics;
  Retirement retirement;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->accepting = false;
    state->deliveryValid = false;
    state->delivery = {};
    finalStatistics = state->statistics;
    retirement = state->retirement;
  }

  // This callback runs after FFmpeg cleanup/destruction, on the owner thread.
  // It can report final session metrics without making Stop() wait for retirement.
  if (retirement) retirement(finalStatistics);

  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->workerExited = true;
  }
  state->changed.notify_all();
}
