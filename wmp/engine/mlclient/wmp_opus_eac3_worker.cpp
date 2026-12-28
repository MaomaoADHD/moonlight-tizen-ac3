#include "wmp_opus_eac3_worker.h"

#include "audio_transcode_worker.hpp"
#include "opus_eac3_transcoder.hpp"
#include "Limelight.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace {

class WmpOpusDolbyTranscodeProcessor final : public AudioTranscodeProcessor {
public:
  struct Control {
    std::atomic<bool> upmixPending{false};
    std::atomic<bool> upmixEnabled{false};
    std::atomic<uint64_t> upmixRequestId{0};
    std::atomic<int> failureCode{0};
    std::atomic<int> failureStage{0};
    std::atomic<int> failureAvError{0};
    std::atomic<uint32_t> averageLatencyUs{0};

    void RequestUpmixEnabled(bool enabled, uint64_t requestId) {
      upmixEnabled.store(enabled, std::memory_order_relaxed);
      upmixRequestId.store(requestId, std::memory_order_relaxed);
      upmixPending.store(true, std::memory_order_release);
    }
  };

  WmpOpusDolbyTranscodeProcessor(
      const OPUS_MULTISTREAM_CONFIGURATION& opus, int outputChannels,
      std::shared_ptr<Control> control)
      : m_Opus(opus), m_OutputChannels(outputChannels),
        m_Control(std::move(control)) {}

  bool Initialize() override {
    m_SourceArrivedAt = {};
    m_HaveSourceArrival = false;
    try {
      m_Initialized = m_Transcoder.Initialize(
          &m_Opus, m_OutputChannels, true, true, 0);
    } catch (...) {
      m_Initialized = false;
    }
    if (m_Initialized) {
      try {
        m_Transcoder.SetUpmixEnabled(
            m_Control->upmixEnabled.load(std::memory_order_acquire));
      } catch (...) {
        m_Transcoder.Cleanup();
        m_Initialized = false;
      }
    }
    if (m_Initialized) {
      m_HasInitializedBefore = true;
    } else {
      m_Transcoder.Cleanup();
      if (m_HasInitializedBefore) CompletePendingUpmix(false);
      if (m_HasInitializedBefore) wmp_audio_transcode_failed();
    }
    PublishDiagnostics();
    return m_Initialized;
  }

  bool Process(const AudioTranscodeInput& input,
               std::vector<AudioTranscodeOutput>& output) override {
    output.clear();
    if (!m_Initialized || input.data.empty() ||
        input.data.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
      CompletePendingUpmix(false);
      wmp_audio_transcode_failed();
      return false;
    }

    if (!m_HaveSourceArrival) {
      m_SourceArrivedAt = input.arrivedAt;
      m_HaveSourceArrival = true;
    }

    const bool applyUpmix =
        m_Control->upmixPending.exchange(false, std::memory_order_acq_rel);
    const uint64_t requestId = applyUpmix
        ? m_Control->upmixRequestId.load(std::memory_order_acquire) : 0;
    if (applyUpmix) {
      try {
        m_Transcoder.SetUpmixEnabled(
            m_Control->upmixEnabled.load(std::memory_order_acquire));
      } catch (...) {
        if (requestId != 0) CompleteRequest(requestId, false);
        wmp_audio_transcode_failed();
        return false;
      }
    }

    std::vector<std::vector<uint8_t>> encodedPackets;
    bool processed = false;
    try {
      processed = m_Transcoder.Transcode(
          input.data.data(), static_cast<int>(input.data.size()),
          encodedPackets, input.collectStats, 0, 0);
    } catch (...) {
      if (requestId != 0) CompleteRequest(requestId, false);
      wmp_audio_transcode_failed();
      return false;
    }
    PublishDiagnostics();

    if (!processed) {
      if (requestId != 0) CompleteRequest(requestId, false);
      wmp_audio_transcode_failed();
      return false;
    }

    const int frameSamples = m_Transcoder.GetOutputFrameSamples();
    if (frameSamples <= 0) {
      if (requestId != 0) CompleteRequest(requestId, false);
      wmp_audio_transcode_failed();
      return false;
    }

    const int64_t durationUs =
        (static_cast<int64_t>(frameSamples) * 1000000LL) / 48000LL;
    if (durationUs <= 0) {
      if (requestId != 0) CompleteRequest(requestId, false);
      wmp_audio_transcode_failed();
      return false;
    }

    try {
      output.reserve(encodedPackets.size());
      for (auto& encoded : encodedPackets) {
        if (encoded.empty()) continue;
        AudioTranscodeOutput packet;
        packet.data = std::move(encoded);
        packet.durationUs = durationUs;
        packet.generation = input.generation;
        packet.producedAt = AudioTranscodeWorker::Clock::now();
        packet.sourceArrivedAt = m_SourceArrivedAt;
        output.push_back(std::move(packet));
      }
    } catch (...) {
      if (requestId != 0) CompleteRequest(requestId, false);
      wmp_audio_transcode_failed();
      return false;
    }
    if (!output.empty()) m_SourceArrivedAt = input.arrivedAt;
    if (requestId != 0)
      CompleteRequest(requestId,
          m_Control->failureCode.load(std::memory_order_acquire) == 0);
    return true;
  }

  void Cleanup() override {
    m_Transcoder.Cleanup();
    m_Initialized = false;
    m_SourceArrivedAt = {};
    m_HaveSourceArrival = false;
    PublishDiagnostics();
  }

  std::shared_ptr<Control> GetControl() const { return m_Control; }

private:
  void CompleteRequest(uint64_t requestId, bool success) {
    uint64_t expected = requestId;
    if (m_Control->upmixRequestId.compare_exchange_strong(
            expected, 0, std::memory_order_acq_rel)) {
      wmp_audio_transcode_upmix_complete(requestId, success ? 1 : 0);
    }
  }

  void CompletePendingUpmix(bool success) {
    if (!m_Control->upmixPending.exchange(false, std::memory_order_acq_rel))
      return;
    const uint64_t requestId =
        m_Control->upmixRequestId.load(std::memory_order_acquire);
    if (requestId != 0) CompleteRequest(requestId, success);
  }

  void PublishDiagnostics() {
    int code = 0, stage = 0, avError = 0;
    m_Transcoder.GetUpmixFailureDiagnostic(&code, &stage, &avError);
    m_Control->failureStage.store(stage, std::memory_order_relaxed);
    m_Control->failureAvError.store(avError, std::memory_order_relaxed);
    m_Control->failureCode.store(code, std::memory_order_release);

    const double ms = m_Transcoder.GetAverageProcessingLatencyMs();
    const double us = ms > 0.0 ? ms * 1000.0 : 0.0;
    const uint32_t latency = us >= 4294967295.0
        ? 0xffffffffu : static_cast<uint32_t>(us + 0.5);
    m_Control->averageLatencyUs.store(latency, std::memory_order_release);
  }

  OPUS_MULTISTREAM_CONFIGURATION m_Opus{};
  int m_OutputChannels = 0;
  std::shared_ptr<Control> m_Control;
  OpusDolbyTranscoder m_Transcoder;
  AudioTranscodeWorker::Clock::time_point m_SourceArrivedAt{};
  bool m_HaveSourceArrival = false;
  bool m_Initialized = false;
  bool m_HasInitializedBefore = false;
};

std::mutex s_WorkerMutex;
std::unique_ptr<AudioTranscodeWorker> s_Worker;
std::shared_ptr<WmpOpusDolbyTranscodeProcessor::Control> s_Control;

} // namespace

extern "C" int wmp_opus_eac3_worker_start(
    const void* opusConfiguration, int outputChannels,
    uint32_t inputMaxAgeUs) {
  if (opusConfiguration == nullptr || inputMaxAgeUs == 0) return -1;
  const auto* opus =
      static_cast<const OPUS_MULTISTREAM_CONFIGURATION*>(opusConfiguration);
  if (opus->sampleRate <= 0 || opus->samplesPerFrame <= 0) return -1;

  AudioTranscodeWorker::Limits limits;
  limits.inputMaxAge = std::chrono::microseconds(inputMaxAgeUs);
  limits.inputPacketDuration = std::chrono::microseconds(
      (static_cast<int64_t>(opus->samplesPerFrame) * 1000000LL +
       opus->sampleRate - 1) / opus->sampleRate);
  if (limits.MaxPendingPackets() == 0) return -1;

  std::lock_guard<std::mutex> lock(s_WorkerMutex);
  if (s_Worker) return -1;

  try {
    OPUS_MULTISTREAM_CONFIGURATION config = *opus;
    auto processor = std::unique_ptr<WmpOpusDolbyTranscodeProcessor>(
        new WmpOpusDolbyTranscodeProcessor(config, outputChannels,
            std::make_shared<WmpOpusDolbyTranscodeProcessor::Control>()));
    s_Control = processor->GetControl();

    AudioTranscodeWorker::Delivery delivery =
        [](AudioTranscodeOutput&& packet) {
          if (packet.data.empty() || packet.durationUs <= 0) return false;
          return wmp_audio_submit_transcoded_packet(
              packet.data.data(), static_cast<uint32_t>(packet.data.size()),
              static_cast<uint64_t>(packet.durationUs) * 1000ULL,
              packet.generation) == 0;
        };
    s_Worker.reset(new AudioTranscodeWorker(
        std::move(processor), std::move(delivery), limits));
  } catch (...) {
    s_Worker.reset();
    s_Control.reset();
    return -1;
  }
  bool started = false;
  try {
    started = s_Worker->Start();
  } catch (...) {
    s_Worker.reset();
    s_Control.reset();
    return -1;
  }
  if (!started) {
    s_Worker->Stop();
    s_Worker->WaitForRetirement();
    s_Worker.reset();
    s_Control.reset();
    return -1;
  }
  return 0;
}

extern "C" int wmp_opus_eac3_worker_submit(
    const uint8_t* data, int size, int collectStats, uint64_t generation) {
  if (data == nullptr || size <= 0) return -1;
  std::lock_guard<std::mutex> lock(s_WorkerMutex);
  if (!s_Worker) return -1;
  try {
    AudioTranscodeInput input;
    input.data.assign(data, data + size);
    input.collectStats = collectStats != 0;
    input.generation = generation;
    (void)s_Worker->Submit(std::move(input));
  } catch (...) {
    return 0; // Drop this input under memory pressure; keep the stream alive.
  }
  return 0;
}

extern "C" void wmp_opus_eac3_worker_stop(void) {
  {
    std::lock_guard<std::mutex> lock(s_WorkerMutex);
    if (!s_Worker) {
      s_Control.reset();
      return;
    }
    s_Worker->Stop();
  }
  s_Worker->WaitForRetirement();
  std::lock_guard<std::mutex> lock(s_WorkerMutex);
  s_Worker.reset();
  s_Control.reset();
}

extern "C" int wmp_opus_eac3_worker_buffer_utilization_percent(void) {
  // The stats overlay must never wait for worker startup, submission, or retirement.
  std::unique_lock<std::mutex> lock(s_WorkerMutex, std::try_to_lock);
  if (!lock.owns_lock()) return -1;
  return s_Worker ? s_Worker->GetBufferUtilizationPercent() : -1;
}

extern "C" int wmp_opus_eac3_worker_set_upmix_enabled(int enabled) {
  std::lock_guard<std::mutex> lock(s_WorkerMutex);
  if (!s_Worker || !s_Control) return -1;
  const uint64_t requestId = 0;
  s_Control->RequestUpmixEnabled(enabled != 0, requestId);
  return 0;
}

extern "C" int wmp_opus_eac3_worker_set_upmix_request_id(uint64_t requestId) {
  std::lock_guard<std::mutex> lock(s_WorkerMutex);
  if (!s_Worker || !s_Control || requestId == 0 || requestId == UINT64_MAX)
    return -1;
  const bool enabled = s_Control->upmixEnabled.load(std::memory_order_acquire);
  s_Control->RequestUpmixEnabled(enabled, requestId);
  return 0;
}

extern "C" int wmp_opus_eac3_worker_get_upmix_failure_diagnostic(
    int* failureCode, int* failureStage, int* failureAvError) {
  if (!failureCode || !failureStage || !failureAvError) return -1;
  std::lock_guard<std::mutex> lock(s_WorkerMutex);
  if (!s_Control) return -1;
  *failureCode = s_Control->failureCode.load(std::memory_order_acquire);
  *failureStage = s_Control->failureStage.load(std::memory_order_relaxed);
  *failureAvError = s_Control->failureAvError.load(std::memory_order_relaxed);
  return 0;
}

extern "C" uint32_t wmp_opus_eac3_worker_average_latency_us(void) {
  std::lock_guard<std::mutex> lock(s_WorkerMutex);
  return s_Control ? s_Control->averageLatencyUs.load(std::memory_order_acquire) : 0;
}
