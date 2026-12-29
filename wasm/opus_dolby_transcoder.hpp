#pragma once

#include <atomic>
#include "surround_upmix.hpp"
#include "opus_dolby_transcode_diagnostics.hpp"
#include "surround_upmix_matrix.h"
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct AVAudioFifo;
struct SwrContext;

class OpusDolbyTranscoder {
public:
  OpusDolbyTranscoder() = default;
  ~OpusDolbyTranscoder();

  OpusDolbyTranscoder(const OpusDolbyTranscoder&) = delete;
  OpusDolbyTranscoder& operator=(const OpusDolbyTranscoder&) = delete;

  bool Initialize(const void* opusConfiguration, int outputChannels,
    bool useBackSurround, bool eac3, uint16_t preSkipSamples = 0);
  bool SetUpmixEnabled(bool enabled);
  bool Transcode(const uint8_t* data, int size,
    std::vector<std::vector<uint8_t>>& encodedPackets,
    uint32_t skipSamples = 0, uint32_t discardPaddingSamples = 0,
    bool* upmixStateApplied = nullptr);
  void Cleanup();
  int GetOutputFrameSamples() const;
  void SetDiagnostics(std::shared_ptr<OpusDolbyTranscodeDiagnostics> diagnostics) {
    m_Diagnostics = std::move(diagnostics);
  }
#if defined(MOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS)
  const SurroundUpmixFilter::Diagnostics& GetUpmixFilterDiagnosticsForTest() const {
    return m_UpmixFilter.GetDiagnostics();
  }
  bool IsUpmixEffectivelyEnabledForTest() const {
    return m_UpmixEnabled.load(std::memory_order_acquire);
  }
#endif

private:
  bool DrainEncoder(std::vector<std::vector<uint8_t>>& encodedPackets,
                    bool upmixActive);
  bool EnsureMatrixFrame();
  bool EnsureInputFormatConverter(const AVFrame* input);

  std::shared_ptr<OpusDolbyTranscodeDiagnostics> m_Diagnostics;
  SurroundUpmixFilter m_UpmixFilter;
  SurroundUpmixMatrixState m_MatrixState{};
  std::atomic<bool> m_MatrixResetRequested{false};
  AVFrame* m_MatrixFrame = nullptr;
  std::atomic<bool> m_UpmixEnabled{false};
  bool m_UpmixRequestedEnabled = false;
  AVCodecContext* m_DecoderContext = nullptr;
  AVCodecContext* m_EncoderContext = nullptr;
  AVFrame* m_DecodedFrame = nullptr;
  AVFrame* m_NormalizedFrame = nullptr;
  AVFrame* m_EncodeFrame = nullptr;
  AVFrame* m_ResampledFrame = nullptr;
  AVPacket* m_EncodedPacket = nullptr;
  AVAudioFifo* m_AudioFifo = nullptr;
  SwrContext* m_Resampler = nullptr;
  SwrContext* m_FormatConverter = nullptr;
  uint64_t m_InputChannelLayout = 0;
  uint64_t m_ChannelLayout = 0;
  int m_InputChannels = 0;
  int m_InputSampleFormat = -1;
  int m_Channels = 0;
  int64_t m_NextEncoderPts = 0;
};
