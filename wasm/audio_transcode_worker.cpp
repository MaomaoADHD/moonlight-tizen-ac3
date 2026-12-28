#include "audio_transcode_worker.hpp"

#include <utility>

AudioTranscodeWorker::AudioTranscodeWorker(
    std::unique_ptr<AudioTranscodeProcessor> processor, Delivery delivery)
    : AudioTranscodeWorker(std::move(processor), std::move(delivery), Limits{}) {}

AudioTranscodeWorker::AudioTranscodeWorker(
    std::unique_ptr<AudioTranscodeProcessor> processor, Delivery delivery,
    Limits limits, Completion completion) {
  if (limits.inputMaxPackets == 0) limits.inputMaxPackets = 1;
  if (limits.inputMaxAge.count() < 0) {
    limits.inputMaxAge = std::chrono::microseconds::zero();
  }
  m_State = std::make_shared<State>(
      std::move(processor), std::move(delivery), limits,
      std::move(completion));
}

AudioTranscodeWorker::~AudioTranscodeWorker() {
  Stop();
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

void AudioTranscodeWorker::Stop() {
  auto state = m_State;
  if (!state) return;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->accepting = false;
    state->stopRequested = true;
    state->deliveryValid = false;
    state->inputQueue.clear();
  }
  state->changed.notify_all();
}

void AudioTranscodeWorker::WaitForRetirement() {
  auto state = m_State;
  if (!state) return;
  std::unique_lock<std::mutex> lock(state->mutex);
  state->changed.wait(lock, [&] { return state->workerExited; });
}

bool AudioTranscodeWorker::Submit(AudioTranscodeInput input) {
  if (input.data.empty()) return false;
  if (input.arrivedAt.time_since_epoch().count() == 0) {
    input.arrivedAt = Clock::now();
  }

  auto state = m_State;
  const auto now = Clock::now();
  std::lock_guard<std::mutex> lock(state->mutex);
  if (!state->accepting || state->stopRequested) return false;

  if (now - input.arrivedAt >= state->limits.inputMaxAge) {
    ++state->statistics.inputDroppedAge;
    return false;
  }

  // Expire old pending Opus first. Never wait for FFmpeg or EMSS here.
  while (!state->inputQueue.empty() &&
         now - state->inputQueue.front().arrivedAt >= state->limits.inputMaxAge) {
    state->inputQueue.pop_front();
    ++state->statistics.inputDroppedAge;
  }

  // A hard count cap is only a memory-safety backstop. Under normal packet
  // rates the age policy is expected to govern queue turnover first.
  while (state->inputQueue.size() >= state->limits.inputMaxPackets) {
    state->inputQueue.pop_front();
    ++state->statistics.inputDroppedCapacity;
  }

  state->inputQueue.push_back(std::move(input));
  ++state->statistics.inputAccepted;
  state->changed.notify_one();
  return true;
}

AudioTranscodeWorker::Statistics AudioTranscodeWorker::GetStatistics() const {
  auto state = m_State;
  std::lock_guard<std::mutex> lock(state->mutex);
  return state->statistics;
}

void AudioTranscodeWorker::ProcessingThread(std::shared_ptr<State> state) {
  // Transfer processor ownership to this thread before any FFmpeg operation.
  auto processor = std::move(state->processor);
  const bool initialized = processor && processor->Initialize();
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->initializationSucceeded = initialized;
    state->initializationComplete = true;
  }
  state->changed.notify_all();

  if (initialized) {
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
      }

      // Recheck age at dequeue: a packet can become stale while waiting for
      // the previous FFmpeg operation or synchronous EMSS AppendPacket().
      if (Clock::now() - input.arrivedAt >= state->limits.inputMaxAge) {
        std::lock_guard<std::mutex> lock(state->mutex);
        ++state->statistics.inputDroppedAge;
        continue;
      }

      std::vector<AudioTranscodeOutput> output;
      if (!processor->Process(input, output)) {
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          ++state->statistics.processingFailures;
        }
        if (input.completionToken != 0 && state->completion) {
          state->completion(input.completionToken, false);
        }
        continue;
      }

      // No output queue and no delivery thread: deliver every access unit
      // synchronously on the FFmpeg-owner thread. Completion is reported only
      // after every access unit produced for this input has been accepted.
      bool hasDeliverableOutput = false;
      bool allOutputDelivered = true;
      for (auto& packet : output) {
        if (packet.data.empty() || packet.durationUs <= 0) continue;
        hasDeliverableOutput = true;
        if (packet.producedAt.time_since_epoch().count() == 0) {
          packet.producedAt = Clock::now();
        }

        Delivery delivery;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          ++state->statistics.outputProduced;
          if (!state->deliveryValid || state->stopRequested) {
            allOutputDelivered = false;
            break;
          }

          // This is the delivery admission point. If Stop() wins the mutex
          // first, no new callback starts. Otherwise this call is in flight.
          state->deliveryActive = true;
          delivery = state->delivery;
        }

        const bool delivered = delivery(std::move(packet));
        if (!delivered) allOutputDelivered = false;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          state->deliveryActive = false;
          if (delivered) {
            ++state->statistics.outputDelivered;
          } else {
            ++state->statistics.deliveryFailures;
          }
        }
        state->changed.notify_all();
        if (!delivered) break;
      }
      if (hasDeliverableOutput && input.completionToken != 0 && state->completion) {
        state->completion(input.completionToken, allOutputDelivered);
      }
    }
  }

  // Cleanup and processor destruction are exclusively performed here,
  // on the same thread that initialized and processed FFmpeg.
  if (processor) {
    processor->Cleanup();
    processor.reset();
  }

  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->accepting = false;
    state->deliveryValid = false;
    state->delivery = {};
    state->workerExited = true;
  }
  state->changed.notify_all();
}
