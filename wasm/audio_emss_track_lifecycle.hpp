#pragma once

#include "audio_transcode_session.hpp"

#include <cstdint>
#include <mutex>
#include <optional>

// A registration-scoped view of the asynchronous EMSS audio-track callbacks.
// The registration token must be captured by the AddTrack completion/listener
// adapter; callbacks without that identity cannot distinguish a delayed event
// from an event belonging to a replacement track.
class AudioEmssTrackLifecycle {
public:
  struct Registration {
    uint64_t generation = 0;
  };

  Registration BeginRegistration();
  bool OnTrackOpen(const Registration& registration);
  bool OnSessionIdChanged(const Registration& registration, uint64_t sessionId);
  bool OnTrackClosed(const Registration& registration);

  // Returns a transcode token only after both independent EMSS conditions
  // (track open and session ID known) have arrived for this registration.
  std::optional<AudioTranscodeSessionToken> TakeReadySession();
  bool IsReady(const Registration& registration) const;
  bool IsCurrent(const AudioTranscodeSessionToken& token) const;
  void Invalidate();

private:
  struct State {
    Registration registration;
    bool trackOpen = false;
    bool sessionIdKnown = false;
    bool tokenIssued = false;
    uint64_t sessionId = 0;
    std::optional<AudioTranscodeSessionToken> token;
  };

  mutable std::mutex m_Mutex;
  uint64_t m_NextRegistration = 1;
  State m_State;
  AudioTranscodeSessionCoordinator m_Sessions;
};
