#pragma once

#include "audio_transcode_worker.hpp"
#include "dolby_decoder.hpp"

#include <atomic>
#include <cstdint>
#include <memory>

class OpusPcmTranscodeControl {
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
  friend class OpusPcmTranscodeProcessor;
  std::atomic<bool> m_UpmixEnabled{false};
  std::atomic<bool> m_UpmixChangePending{false};
  std::atomic<uint64_t> m_RequestToken{0};
  std::atomic<int32_t> m_RequestSessionId{0};
  std::atomic<uint64_t> m_RequestGeneration{0};
  std::atomic<bool> m_RequestAccepted{false};
};

class OpusPcmTranscodeProcessor final : public AudioTranscodeProcessor {
public:
  struct Configuration {
    int sampleRate = 48000;
    int inputChannels = 2;
    int outputChannels = 2;
    int streams = 1;
    int coupledStreams = 1;
    uint8_t mapping[8]{};
    DolbyOpusOutputLayout outputLayout = DolbyOpusOutputLayout::Discrete;
  };

  OpusPcmTranscodeProcessor(
      Configuration configuration,
      std::shared_ptr<OpusPcmTranscodeControl> control);
  ~OpusPcmTranscodeProcessor() override;

  bool Initialize() override;
  bool Process(const AudioTranscodeInput& input,
               std::vector<AudioTranscodeOutput>& output) override;
  void Cleanup() override;

private:
  Configuration m_Configuration;
  std::shared_ptr<OpusPcmTranscodeControl> m_Control;
  std::unique_ptr<DolbySoftwareDecoder> m_Decoder;
  std::vector<int16_t> m_Pcm;
  int m_SampleCount = 0;
  int64_t m_NextOutputPtsUs = 0;
  AudioTranscodeWorker::Clock::time_point m_SourceArrivedAt{};
  bool m_HaveSourceArrival = false;
  bool m_HaveOutputPts = false;
  bool m_Initialized = false;
};
