#pragma once

#include <cstdint>

struct AudioTranscodeStageMetrics {
  uint64_t calls = 0;
  uint64_t totalUs = 0;
  uint64_t maxUs = 0;

  void Record(uint64_t elapsedUs) {
    ++calls;
    totalUs += elapsedUs;
    if (elapsedUs > maxUs) maxUs = elapsedUs;
  }
};

// Written only by the FFmpeg-owning worker. Read only by its retirement
// callback after processing has stopped, so this deliberately needs no locks
// or atomics on the real-time audio path.
struct OpusDolbyTranscodeDiagnostics {
  AudioTranscodeStageMetrics decoderSend;
  AudioTranscodeStageMetrics decoderReceive;
  AudioTranscodeStageMetrics formatConversion;
  AudioTranscodeStageMetrics shadowResamplerInit;
  AudioTranscodeStageMetrics bypassStaging;
  AudioTranscodeStageMetrics upmixProcessing;
  AudioTranscodeStageMetrics upmixFifoWrite;
  AudioTranscodeStageMetrics encoderFifoRead;
  AudioTranscodeStageMetrics encoderSend;
  AudioTranscodeStageMetrics encoderReceive;

  uint64_t inputPackets = 0;
  uint64_t decodedFrames = 0;
  uint64_t decodedSamples = 0;
  uint64_t upmixProcessCalls = 0;
  uint64_t upmixInputSamples = 0;
  uint64_t upmixOutputSamples = 0;
  uint64_t upmixFailures = 0;
  uint64_t upmixFifoSamplesRequested = 0;
  uint64_t upmixFifoSamplesWritten = 0;
  uint64_t upmixFifoWriteFailures = 0;
  uint64_t fifoMaxSamples = 0;
  uint64_t encoderFramesSent = 0;
  uint64_t encoderPacketsReceived = 0;
  uint64_t encoderBytesReceived = 0;
  uint64_t upmixEncoderFramesSent = 0;
  uint64_t upmixEncoderPacketsReceived = 0;
  uint64_t upmixEncoderBytesReceived = 0;
};
