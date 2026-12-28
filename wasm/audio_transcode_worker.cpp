#include "audio_transcode_worker.hpp"

#include <algorithm>
#include <utility>

AudioTranscodeWorker::AudioTranscodeWorker(
    std::unique_ptr<AudioTranscodeProcessor> processor, Delivery delivery)
    : AudioTranscodeWorker(std::move(processor), std::move(delivery), Limits{}) {}

AudioTranscodeWorker::AudioTranscodeWorker(
    std::unique_ptr<AudioTranscodeProcessor> processor, Delivery delivery,
    Limits limits)
    : m_Processor(std::move(processor)), m_Limits(limits),
      m_Statistics(std::make_shared<StatisticsState>()) {
  if (m_Limits.inputMaxPackets == 0) m_Limits.inputMaxPackets = 1;
  if (m_Limits.outputMaxPackets == 0) m_Limits.outputMaxPackets = 1;
  if (m_Limits.inputMaxAge.count() < 0) m_Limits.inputMaxAge = std::chrono::microseconds::zero();
  if (m_Limits.outputMaxAge.count() < 0) m_Limits.outputMaxAge = std::chrono::microseconds::zero();
  if (m_Limits.outputMaxDuration.count() < 0) {
    m_Limits.outputMaxDuration = std::chrono::microseconds::zero();
  }
  m_DeliveryState = std::make_shared<DeliveryState>(
      std::move(delivery), m_Limits, m_Statistics);
}

AudioTranscodeWorker::~AudioTranscodeWorker() { Stop(); }

bool AudioTranscodeWorker::Start() {
  {
    std::lock_guard<std::mutex> lock(m_StateMutex);
    if (m_EverStarted || !m_Processor || !m_DeliveryState->delivery) return false;
    m_EverStarted = true;
    m_InitializationComplete = false;
    m_InitializationSucceeded = false;
  }
  {
    std::lock_guard<std::mutex> lock(m_InputMutex);
    m_Accepting = true;
    m_StopRequested = false;
  }
  {
    std::lock_guard<std::mutex> lock(m_DeliveryState->mutex);
    m_DeliveryState->invalidated = false;
    m_DeliveryState->processingFinished = false;
    m_DeliveryState->deliveryExited = false;
  }

  // The detached thread owns all data it touches through DeliveryState. It
  // never dereferences this worker, so worker destruction cannot invalidate
  // an in-flight callback's queue, callback closure, limits, or counters.
  auto deliveryState = m_DeliveryState;
  std::thread([deliveryState] {
    DeliveryThread(deliveryState);
  }).detach();
  m_ProcessingThread = std::thread(&AudioTranscodeWorker::ProcessingThread, this);

  std::unique_lock<std::mutex> lock(m_StateMutex);
  m_StateChanged.wait(lock, [this] { return m_InitializationComplete; });
  const bool initialized = m_InitializationSucceeded;
  lock.unlock();
  if (!initialized) Stop();
  return initialized;
}

void AudioTranscodeWorker::WaitForDeliveryRetirement() {
  auto state = m_DeliveryState;
  if (!state) return;
  std::unique_lock<std::mutex> lock(state->mutex);
  state->changed.wait(lock, [&] { return state->deliveryExited; });
}

void AudioTranscodeWorker::Stop() {
  {
    std::lock_guard<std::mutex> lock(m_InputMutex);
    m_Accepting = false;
    m_StopRequested.store(true, std::memory_order_release);
    m_InputQueue.clear();
  }
  m_InputChanged.notify_all();

  // Logical delivery shutdown is independent of callback completion. A
  // callback already entered is allowed to finish; queued callbacks are lost.
  {
    std::lock_guard<std::mutex> lock(m_DeliveryState->mutex);
    m_DeliveryState->invalidated = true;
    m_DeliveryState->queue.clear();
    m_DeliveryState->queuedDurationUs = 0;
    m_DeliveryState->processingFinished = true;
  }
  m_DeliveryState->changed.notify_all();

  // This join is intentional: it guarantees Process has stopped and Cleanup
  // plus processor destruction have run on the FFmpeg owner thread.
  if (m_ProcessingThread.joinable()) m_ProcessingThread.join();
}

bool AudioTranscodeWorker::Submit(AudioTranscodeInput input) {
  if (input.data.empty()) return false;
  if (input.arrivedAt.time_since_epoch().count() == 0) input.arrivedAt = Clock::now();
  const auto now = Clock::now();
  std::lock_guard<std::mutex> lock(m_InputMutex);
  if (!m_Accepting || m_StopRequested.load(std::memory_order_acquire)) return false;

  while (!m_InputQueue.empty() &&
         now - m_InputQueue.front().arrivedAt > m_Limits.inputMaxAge) {
    m_InputQueue.pop_front();
    std::lock_guard<std::mutex> statsLock(m_Statistics->mutex);
    ++m_Statistics->value.inputDroppedAge;
  }
  while (m_InputQueue.size() >= m_Limits.inputMaxPackets) {
    m_InputQueue.pop_front();
    std::lock_guard<std::mutex> statsLock(m_Statistics->mutex);
    ++m_Statistics->value.inputDroppedCapacity;
  }
  m_InputQueue.push_back(std::move(input));
  {
    std::lock_guard<std::mutex> statsLock(m_Statistics->mutex);
    ++m_Statistics->value.inputAccepted;
  }
  m_InputChanged.notify_one();
  return true;
}

AudioTranscodeWorker::Statistics AudioTranscodeWorker::GetStatistics() const {
  std::lock_guard<std::mutex> lock(m_Statistics->mutex);
  return m_Statistics->value;
}

void AudioTranscodeWorker::ProcessingThread() {
  const bool initialized = m_Processor->Initialize();
  {
    std::lock_guard<std::mutex> lock(m_StateMutex);
    m_InitializationSucceeded = initialized;
    m_InitializationComplete = true;
  }
  m_StateChanged.notify_all();

  if (initialized) {
    for (;;) {
      AudioTranscodeInput input;
      {
        std::unique_lock<std::mutex> lock(m_InputMutex);
        m_InputChanged.wait(lock, [this] {
          return m_StopRequested.load(std::memory_order_acquire) || !m_InputQueue.empty();
        });
        if (m_StopRequested.load(std::memory_order_acquire)) break;
        input = std::move(m_InputQueue.front());
        m_InputQueue.pop_front();
      }
      if (Clock::now() - input.arrivedAt > m_Limits.inputMaxAge) {
        std::lock_guard<std::mutex> lock(m_Statistics->mutex);
        ++m_Statistics->value.inputDroppedAge;
        continue;
      }
      std::vector<AudioTranscodeOutput> output;
      if (!m_Processor->Process(input, output)) {
        std::lock_guard<std::mutex> lock(m_Statistics->mutex);
        ++m_Statistics->value.processingFailures;
        continue;
      }
      for (auto& packet : output) PublishOutput(std::move(packet));
    }
  }

  // Initialize, Process, Cleanup and destruction all remain on this thread.
  m_Processor->Cleanup();
  m_Processor.reset();
  {
    std::lock_guard<std::mutex> lock(m_DeliveryState->mutex);
    m_DeliveryState->processingFinished = true;
  }
  m_DeliveryState->changed.notify_all();
}

void AudioTranscodeWorker::PublishOutput(AudioTranscodeOutput&& output) {
  if (output.data.empty() || output.durationUs <= 0) return;
  if (output.producedAt.time_since_epoch().count() == 0) output.producedAt = Clock::now();
  const auto now = Clock::now();
  auto& state = *m_DeliveryState;
  std::lock_guard<std::mutex> lock(state.mutex);
  if (state.invalidated) return;
  if (now - output.producedAt > m_Limits.outputMaxAge) {
    std::lock_guard<std::mutex> statsLock(m_Statistics->mutex);
    ++m_Statistics->value.outputDroppedAge;
    return;
  }
  if (output.durationUs > m_Limits.outputMaxDuration.count()) {
    std::lock_guard<std::mutex> statsLock(m_Statistics->mutex);
    ++m_Statistics->value.outputDroppedCapacity;
    return;
  }
  while (!state.queue.empty() &&
         (state.queue.size() >= m_Limits.outputMaxPackets ||
          state.queuedDurationUs + output.durationUs > m_Limits.outputMaxDuration.count())) {
    state.queuedDurationUs -= state.queue.front().durationUs;
    state.queue.pop_front();
    std::lock_guard<std::mutex> statsLock(m_Statistics->mutex);
    ++m_Statistics->value.outputDroppedCapacity;
  }
  state.queuedDurationUs += output.durationUs;
  state.queue.push_back(std::move(output));
  {
    std::lock_guard<std::mutex> statsLock(m_Statistics->mutex);
    ++m_Statistics->value.outputProduced;
  }
  state.changed.notify_one();
}

void AudioTranscodeWorker::DeliveryThread(std::shared_ptr<DeliveryState> state) {
  for (;;) {
    AudioTranscodeOutput output;
    {
      std::unique_lock<std::mutex> lock(state->mutex);
      state->changed.wait(lock, [&] {
        return state->invalidated || !state->queue.empty() || state->processingFinished;
      });
      if (state->invalidated || (state->queue.empty() && state->processingFinished)) {
        state->deliveryExited = true;
        lock.unlock();
        state->changed.notify_all();
        return;
      }
      output = std::move(state->queue.front());
      state->queuedDurationUs -= output.durationUs;
      state->queue.pop_front();
      // Removing an item while holding this lock is the callback-entry
      // linearization point. Stop either invalidates before this point or
      // treats this callback as already in flight.
    }
    if (Clock::now() - output.producedAt > state->limits.outputMaxAge) {
      std::lock_guard<std::mutex> lock(state->statistics->mutex);
      ++state->statistics->value.outputDroppedAge;
      continue;
    }
    if (state->delivery(std::move(output))) {
      std::lock_guard<std::mutex> lock(state->statistics->mutex);
      ++state->statistics->value.outputDelivered;
    } else {
      std::lock_guard<std::mutex> lock(state->statistics->mutex);
      ++state->statistics->value.deliveryFailures;
    }
  }
}
