#include "audio_transcode_worker.hpp"

#include <algorithm>
#include <utility>

AudioTranscodeWorker::AudioTranscodeWorker(
    std::unique_ptr<AudioTranscodeProcessor> processor, Delivery delivery)
    : AudioTranscodeWorker(std::move(processor), std::move(delivery), Limits{}) {}

AudioTranscodeWorker::AudioTranscodeWorker(
    std::unique_ptr<AudioTranscodeProcessor> processor, Delivery delivery,
    Limits limits)
    : m_Processor(std::move(processor)),
      m_Delivery(std::move(delivery)),
      m_Limits(limits) {
  if (m_Limits.inputMaxPackets == 0) m_Limits.inputMaxPackets = 1;
  if (m_Limits.outputMaxPackets == 0) m_Limits.outputMaxPackets = 1;
  if (m_Limits.inputMaxAge.count() < 0) m_Limits.inputMaxAge = std::chrono::microseconds::zero();
  if (m_Limits.outputMaxAge.count() < 0) m_Limits.outputMaxAge = std::chrono::microseconds::zero();
  if (m_Limits.outputMaxDuration.count() < 0) {
    m_Limits.outputMaxDuration = std::chrono::microseconds::zero();
  }
}

AudioTranscodeWorker::~AudioTranscodeWorker() {
  Stop();
}

bool AudioTranscodeWorker::Start() {
  {
    std::lock_guard<std::mutex> lock(m_StateMutex);
    if (m_EverStarted || !m_Processor || !m_Delivery) return false;
    m_Started = true;
    m_EverStarted = true;
  }

  {
    std::lock_guard<std::mutex> lock(m_InputMutex);
    m_Accepting = true;
    m_StopRequested = false;
  }
  {
    std::lock_guard<std::mutex> lock(m_OutputMutex);
    m_ProcessingFinished = false;
  }

  m_DeliveryThread = std::thread(&AudioTranscodeWorker::DeliveryThread, this);
  m_ProcessingThread = std::thread(&AudioTranscodeWorker::ProcessingThread, this);

  std::unique_lock<std::mutex> lock(m_StateMutex);
  m_StateChanged.wait(lock, [this] { return m_InitializationComplete; });
  const bool initialized = m_InitializationSucceeded;
  lock.unlock();

  if (!initialized) Stop();
  return initialized;
}

void AudioTranscodeWorker::Stop() {
  {
    std::lock_guard<std::mutex> lock(m_InputMutex);
    m_Accepting = false;
    m_StopRequested = true;
    m_InputQueue.clear();
  }
  m_InputChanged.notify_all();

  {
    std::lock_guard<std::mutex> lock(m_OutputMutex);
    m_OutputQueue.clear();
    m_OutputQueuedDurationUs = 0;
  }
  m_OutputChanged.notify_all();

  if (m_ProcessingThread.joinable()) m_ProcessingThread.join();

  {
    std::lock_guard<std::mutex> lock(m_OutputMutex);
    m_ProcessingFinished = true;
  }
  m_OutputChanged.notify_all();

  if (m_DeliveryThread.joinable()) m_DeliveryThread.join();

  std::lock_guard<std::mutex> stateLock(m_StateMutex);
  m_Started = false;
}

bool AudioTranscodeWorker::Submit(AudioTranscodeInput input) {
  if (input.data.empty()) return false;
  if (input.arrivedAt.time_since_epoch().count() == 0) {
    input.arrivedAt = Clock::now();
  }

  const auto now = Clock::now();
  std::lock_guard<std::mutex> lock(m_InputMutex);
  if (!m_Accepting || m_StopRequested) return false;

  while (!m_InputQueue.empty() &&
         now - m_InputQueue.front().arrivedAt > m_Limits.inputMaxAge) {
    m_InputQueue.pop_front();
    std::lock_guard<std::mutex> statsLock(m_StatisticsMutex);
    ++m_Statistics.inputDroppedAge;
  }

  while (m_InputQueue.size() >= m_Limits.inputMaxPackets) {
    m_InputQueue.pop_front();
    std::lock_guard<std::mutex> statsLock(m_StatisticsMutex);
    ++m_Statistics.inputDroppedCapacity;
  }

  m_InputQueue.push_back(std::move(input));
  {
    std::lock_guard<std::mutex> statsLock(m_StatisticsMutex);
    ++m_Statistics.inputAccepted;
  }
  m_InputChanged.notify_one();
  return true;
}

AudioTranscodeWorker::Statistics AudioTranscodeWorker::GetStatistics() const {
  std::lock_guard<std::mutex> lock(m_StatisticsMutex);
  return m_Statistics;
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
          return m_StopRequested || !m_InputQueue.empty();
        });
        if (m_StopRequested) break;
        input = std::move(m_InputQueue.front());
        m_InputQueue.pop_front();
      }

      if (Clock::now() - input.arrivedAt > m_Limits.inputMaxAge) {
        std::lock_guard<std::mutex> lock(m_StatisticsMutex);
        ++m_Statistics.inputDroppedAge;
        continue;
      }

      std::vector<AudioTranscodeOutput> output;
      if (!m_Processor->Process(input, output)) {
        std::lock_guard<std::mutex> lock(m_StatisticsMutex);
        ++m_Statistics.processingFailures;
        continue;
      }

      for (auto& packet : output) PublishOutput(std::move(packet));
    }
  }

  // Codec teardown always occurs on the same thread that initialized and used it.
  m_Processor->Cleanup();
  // Destroy the processor here as well: production codec wrappers may release
  // FFmpeg resources from their destructors.
  m_Processor.reset();
  {
    std::lock_guard<std::mutex> lock(m_OutputMutex);
    m_ProcessingFinished = true;
  }
  m_OutputChanged.notify_all();
}

void AudioTranscodeWorker::PublishOutput(AudioTranscodeOutput&& output) {
  if (output.data.empty() || output.durationUs <= 0) return;
  if (output.producedAt.time_since_epoch().count() == 0) {
    output.producedAt = Clock::now();
  }
  const auto now = Clock::now();
  std::lock_guard<std::mutex> lock(m_OutputMutex);

  if (m_StopRequested) return;
  if (now - output.producedAt > m_Limits.outputMaxAge) {
    std::lock_guard<std::mutex> statsLock(m_StatisticsMutex);
    ++m_Statistics.outputDroppedAge;
    return;
  }

  if (output.durationUs > m_Limits.outputMaxDuration.count()) {
    std::lock_guard<std::mutex> statsLock(m_StatisticsMutex);
    ++m_Statistics.outputDroppedCapacity;
    return;
  }

  while (!m_OutputQueue.empty() &&
         (m_OutputQueue.size() >= m_Limits.outputMaxPackets ||
          m_OutputQueuedDurationUs + output.durationUs >
              m_Limits.outputMaxDuration.count())) {
    m_OutputQueuedDurationUs -= m_OutputQueue.front().durationUs;
    m_OutputQueue.pop_front();
    std::lock_guard<std::mutex> statsLock(m_StatisticsMutex);
    ++m_Statistics.outputDroppedCapacity;
  }

  if (output.durationUs > m_Limits.outputMaxDuration.count()) {
    std::lock_guard<std::mutex> statsLock(m_StatisticsMutex);
    ++m_Statistics.outputDroppedCapacity;
    return;
  }

  m_OutputQueuedDurationUs += output.durationUs;
  m_OutputQueue.push_back(std::move(output));
  {
    std::lock_guard<std::mutex> statsLock(m_StatisticsMutex);
    ++m_Statistics.outputProduced;
  }
  m_OutputChanged.notify_one();
}

void AudioTranscodeWorker::DeliveryThread() {
  for (;;) {
    AudioTranscodeOutput output;
    {
      std::unique_lock<std::mutex> lock(m_OutputMutex);
      m_OutputChanged.wait(lock, [this] {
        return !m_OutputQueue.empty() || m_ProcessingFinished;
      });
      if (m_OutputQueue.empty() && m_ProcessingFinished) return;
      output = std::move(m_OutputQueue.front());
      m_OutputQueuedDurationUs -= output.durationUs;
      m_OutputQueue.pop_front();
    }

    if (Clock::now() - output.producedAt > m_Limits.outputMaxAge) {
      std::lock_guard<std::mutex> lock(m_StatisticsMutex);
      ++m_Statistics.outputDroppedAge;
      continue;
    }

    if (m_Delivery(std::move(output))) {
      std::lock_guard<std::mutex> lock(m_StatisticsMutex);
      ++m_Statistics.outputDelivered;
    } else {
      std::lock_guard<std::mutex> lock(m_StatisticsMutex);
      ++m_Statistics.deliveryFailures;
    }
  }
}
