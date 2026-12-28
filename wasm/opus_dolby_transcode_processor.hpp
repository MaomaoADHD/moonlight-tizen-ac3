#pragma once

#include "audio_transcode_worker.hpp"
#include "opus_dolby_transcode_diagnostics.hpp"
#if defined(MOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS)
#include "surround_upmix.hpp"
#endif
#include "Limelight.h"

#include <atomic>
#include <cstdint>
#include <memory>

class OpusDolbyTranscodeProcessor;

class OpusDolbyTranscodeControl {
public:
  void RequestUpmixEnabled(bool enabled, uint64_t requestToken = 0,
                           int32_t sessionId = 0, uint64_t generation = 0) {
    m_UpmixEnabled.store(enabled, std::memory_order_release);
    m_RequestSessionId.store(sessionId, std::memory_order_release);
    m_RequestGeneration.store(generation, std::memory_order_release);
    m_RequestToken.store(requestToken, std::memory_order_release);
    m_RequestAccepted.store(false, std::memory_order_release);
    m_UpmixChangePending.store(true, std::memory_order_release);
  }
  uint64_t GetRequestToken() const {
    return m_RequestToken.load(std::memory_order_acquire);
  }
  int32_t GetRequestSessionId() const {
    return m_RequestSessionId.load(std::memory_order_acquire);
  }
  uint64_t GetRequestGeneration() const {
    return m_RequestGeneration.load(std::memory_order_acquire);
  }
  bool IsRequestAccepted() const {
    return m_RequestAccepted.load(std::memory_order_acquire);
  }
  void SetRequestAccepted(bool accepted) {
    m_RequestAccepted.store(accepted, std::memory_order_release);
  }
  void ClearRequestToken(uint64_t expectedToken) {
    if (expectedToken != 0 &&
        m_RequestToken.compare_exchange_strong(
          expectedToken, 0, std::memory_order_acq_rel)) {
      m_RequestAccepted.store(false, std::memory_order_release);
      m_RequestSessionId.store(0, std::memory_order_release);
      m_RequestGeneration.store(0, std::memory_order_release);
    }
  }

private:
  friend class OpusDolbyTranscodeProcessor;
  std::atomic<bool> m_UpmixEnabled{false};
  std::atomic<bool> m_UpmixChangePending{false};
  std::atomic<uint64_t> m_RequestToken{0};
  std::atomic<int32_t> m_RequestSessionId{0};
  std::atomic<uint64_t> m_RequestGeneration{0};
  std::atomic<bool> m_RequestAccepted{false};
};

// Owns the production transcoder and may only be called by AudioTranscodeWorker.
// The control object is safe to retain outside the worker for asynchronous requests.
class OpusDolbyTranscodeProcessor final : public AudioTranscodeProcessor {
public:
  struct Configuration {
    OPUS_MULTISTREAM_CONFIGURATION opus{};
    int outputChannels = 6;
    bool useBackSurround = false;
    bool eac3 = true;
    uint16_t preSkipSamples = 0;
    bool initialUpmixEnabled = false;
    std::shared_ptr<OpusDolbyTranscodeDiagnostics> diagnostics;
  };

  explicit OpusDolbyTranscodeProcessor(
      Configuration configuration,
      std::shared_ptr<OpusDolbyTranscodeControl> control =
          std::make_shared<OpusDolbyTranscodeControl>());
  ~OpusDolbyTranscodeProcessor() override;

  bool Initialize() override;
  bool Process(const AudioTranscodeInput& input,
               std::vector<AudioTranscodeOutput>& output) override;
  void Cleanup() override;

  std::shared_ptr<OpusDolbyTranscodeControl> GetControl() const {
    return m_Control;
  }
#if defined(MOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS)
  const SurroundUpmixFilter::Diagnostics& GetUpmixFilterDiagnosticsForTest() const;
  bool IsUpmixEffectivelyEnabledForTest() const;
  bool WasUpmixStateAppliedForTest() const { return m_LastUpmixStateApplied; }
#endif

private:
  Configuration m_Configuration;
  std::shared_ptr<OpusDolbyTranscodeControl> m_Control;
  class OpusDolbyTranscoderHolder;
  std::unique_ptr<OpusDolbyTranscoderHolder> m_Transcoder;
  int m_OutputFrameSamples = 0;
  int64_t m_FirstInputPtsUs = 0;
  int64_t m_NextOutputPtsUs = 0;
  AudioTranscodeWorker::Clock::time_point m_SourceArrivedAt{};
  bool m_HaveSourceArrival = false;
  bool m_HaveInputPts = false;
  bool m_HaveOutputPts = false;
  bool m_Initialized = false;
#if defined(MOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS)
  bool m_LastUpmixStateApplied = false;
#endif
};
