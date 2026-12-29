#include "audio_transcode_worker.hpp"

#include <algorithm>
#include <utility>

namespace {
template <typename Function>
bool InvokeBoolWithExceptionFallback(Function&& function) {
#if defined(__cpp_exceptions)
  try {
    return function();
  } catch (...) {
    return false;
  }
#else
  return function();
#endif
}

template <typename Function>
void InvokeVoidWithExceptionFallback(Function&& function) {
#if defined(__cpp_exceptions)
  try {
    function();
  } catch (...) {
  }
#else
  function();
#endif
}
} // namespace

AudioTranscodeWorker::AudioTranscodeWorker(
    std::unique_ptr<AudioTranscodeProcessor> processor, Delivery delivery,
    Completion completion, Retirement retirement) {
  m_State = std::make_shared<State>(
      std::move(processor), std::move(delivery),
      std::move(completion), std::move(retirement));
}

AudioTranscodeWorker::~AudioTranscodeWorker() {
  Stop();
}

void AudioTranscodeWorker::Complete(
    const std::shared_ptr<State>& state, uint64_t token, bool success) {
  if (token != 0 && state->completion) state->completion(token, success);
}

bool AudioTranscodeWorker::Start() {
  auto state = m_State;
  std::lock_guard<std::mutex> lock(state->mutex);
  if (state->started || !state->processor || !state->delivery) return false;
  const bool initialized = InvokeBoolWithExceptionFallback(
      [&] { return state->processor->Initialize(); });
  if (!initialized) return false;
  state->started = true;
  state->accepting = true;
  return true;
}

void AudioTranscodeWorker::Stop() {
  auto state = m_State;
  if (!state) return;

  std::unique_ptr<AudioTranscodeProcessor> processor;
  Retirement retirement;
  Statistics statistics;
  {
    std::unique_lock<std::mutex> lock(state->mutex);
    state->accepting = false;
    state->changed.wait(lock, [&] { return !state->processing; });
    if (state->retired) {
      state->changed.wait(lock, [&] { return state->retirementComplete; });
      return;
    }
    state->retired = true;
    processor = std::move(state->processor);
    state->delivery = {};
    retirement = state->retirement;
    statistics = state->statistics;
  }

  if (processor) {
    InvokeVoidWithExceptionFallback([&] { processor->Cleanup(); });
    processor.reset();
  }
  InvokeVoidWithExceptionFallback([&] {
    if (retirement) retirement(statistics);
  });
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->retirementComplete = true;
  }
  state->changed.notify_all();
}

void AudioTranscodeWorker::WaitForRetirement() {
  auto state = m_State;
  if (!state) return;
  std::unique_lock<std::mutex> lock(state->mutex);
  state->changed.wait(lock, [&] { return state->retirementComplete; });
}

// Deliberately process and deliver on the Submit caller; no input backlog or worker thread.
bool AudioTranscodeWorker::Submit(AudioTranscodeInput input) {
  auto state = m_State;
  if (input.data.empty()) return false;

  std::unique_lock<std::mutex> lock(state->mutex);
  if (!state->started || !state->accepting || state->retired ||
      !state->processor || !state->delivery || state->processing) {
    lock.unlock();
    Complete(state, input.completionToken, false);
    return false;
  }
  state->processing = true;
  auto* processor = state->processor.get();
  auto delivery = state->delivery;
  const bool generationChanged = state->haveGeneration &&
      (input.sessionId != state->activeSessionId ||
       input.generation != state->activeGeneration);
  lock.unlock();

  bool success = true;
  if (generationChanged) {
    const bool initialized = InvokeBoolWithExceptionFallback([&] {
      processor->Cleanup();
      return processor->Initialize();
    });
    std::lock_guard<std::mutex> statsLock(state->mutex);
    if (initialized) ++state->statistics.generationResets;
    else ++state->statistics.generationResetFailures;
    success = initialized;
  }

  if (success) {
    lock.lock();
    if (!state->haveGeneration || generationChanged) {
      state->activeSessionId = input.sessionId;
      state->activeGeneration = input.generation;
      state->haveGeneration = true;
    }
    lock.unlock();

    std::vector<AudioTranscodeOutput> output;
    const auto processStart = Clock::now();
    const bool processed = InvokeBoolWithExceptionFallback(
        [&] { return processor->Process(input, output); });
    const auto processEnd = Clock::now();
    const auto processUs = std::chrono::duration_cast<std::chrono::microseconds>(
        processEnd - processStart).count();
    {
      std::lock_guard<std::mutex> statsLock(state->mutex);
      const uint64_t duration = processUs > 0 ? static_cast<uint64_t>(processUs) : 0;
      state->statistics.totalProcessDurationUs += duration;
      state->statistics.maxProcessDurationUs =
          std::max(state->statistics.maxProcessDurationUs, duration);
      ++state->statistics.inputProcessed;
      if (!processed) ++state->statistics.processingFailures;
    }
    success = processed;

    if (processed) {
      for (auto& packet : output) {
        if (packet.data.empty() || packet.durationUs <= 0) continue;
        {
          std::lock_guard<std::mutex> statsLock(state->mutex);
          ++state->statistics.outputProduced;
        }
        if (packet.sessionId == 0) packet.sessionId = input.sessionId;
        if (packet.generation == 0) packet.generation = input.generation;

        const auto deliveryStart = Clock::now();
        const bool delivered = InvokeBoolWithExceptionFallback(
            [&] { return delivery(std::move(packet)); });
        const auto deliveryEnd = Clock::now();
        const auto deliveryUs =
            std::chrono::duration_cast<std::chrono::microseconds>(
                deliveryEnd - deliveryStart).count();
        {
          std::lock_guard<std::mutex> statsLock(state->mutex);
          const uint64_t duration = deliveryUs > 0
              ? static_cast<uint64_t>(deliveryUs) : 0;
          state->statistics.totalDeliveryDurationUs += duration;
          state->statistics.maxDeliveryDurationUs =
              std::max(state->statistics.maxDeliveryDurationUs, duration);
          if (delivered) ++state->statistics.outputDelivered;
          else {
            ++state->statistics.deliveryFailures;
            success = false;
          }
        }
        if (!delivered) break;
      }
    }
  }

  {
    std::lock_guard<std::mutex> finishLock(state->mutex);
    state->processing = false;
  }
  state->changed.notify_all();
  Complete(state, input.completionToken, success);
  return success;
}

AudioTranscodeWorker::Statistics AudioTranscodeWorker::GetStatistics() const {
  auto state = m_State;
  std::lock_guard<std::mutex> lock(state->mutex);
  return state->statistics;
}
