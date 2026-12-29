#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

// Internal identity for one opened EMSS audio-track lifetime. The generation
// is owned by this coordinator; emssSessionId is the external Samsung ID.
struct AudioTranscodeSessionToken {
  uint64_t generation = 0;
  uint64_t emssSessionId = 0;
  std::shared_ptr<std::atomic<bool>> valid;
};

// Coordinates admission and stale-output rejection. It deliberately does not
// own the worker, FFmpeg, or EMSS. Invalidation is non-blocking and safe from
// OnTrackClosed; worker teardown is a separate operation.
class AudioTranscodeSessionCoordinator {
public:
  AudioTranscodeSessionToken Open(uint64_t emssSessionId);
  bool Close(const AudioTranscodeSessionToken& token);
  void CloseCurrent();
  bool IsCurrent(const AudioTranscodeSessionToken& token) const;
  bool Accepts(const AudioTranscodeSessionToken& token) const;
  uint64_t CurrentGeneration() const;

private:
  mutable std::mutex m_Mutex;
  uint64_t m_NextGeneration = 1;
  uint64_t m_CurrentGeneration = 0;
  std::shared_ptr<std::atomic<bool>> m_CurrentValidity;
};
