#include "audio_emss_track_lifecycle.hpp"

AudioEmssTrackLifecycle::Registration
AudioEmssTrackLifecycle::BeginRegistration() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_Sessions.CloseCurrent();
  m_State = State{};
  m_State.registration.generation = m_NextRegistration++;
  return m_State.registration;
}

bool AudioEmssTrackLifecycle::OnTrackOpen(
    const Registration& registration) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (registration.generation == 0 ||
      registration.generation != m_State.registration.generation) {
    return false;
  }
  m_State.trackOpen = true;
  return true;
}

bool AudioEmssTrackLifecycle::OnSessionIdChanged(
    const Registration& registration, uint64_t sessionId) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (registration.generation == 0 ||
      registration.generation != m_State.registration.generation) {
    return false;
  }
  if (m_State.sessionIdKnown && m_State.sessionId != sessionId &&
      m_State.token) {
    // EMSS changed the external track identity without changing the
    // registration. Retire the old transcode generation before publishing
    // the replacement identity.
    m_Sessions.Close(*m_State.token);
    m_State.token.reset();
    m_State.tokenIssued = false;
  }
  m_State.sessionId = sessionId;
  m_State.sessionIdKnown = true;
  return true;
}

bool AudioEmssTrackLifecycle::OnTrackClosed(
    const Registration& registration) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (registration.generation == 0 ||
      registration.generation != m_State.registration.generation) {
    return false;
  }
  if (m_State.token) {
    m_Sessions.Close(*m_State.token);
  } else {
    m_Sessions.CloseCurrent();
  }
  m_State.trackOpen = false;
  m_State.sessionIdKnown = false;
  m_State.sessionId = 0;
  m_State.token.reset();
  m_State.tokenIssued = false;
  return true;
}

std::optional<AudioTranscodeSessionToken>
AudioEmssTrackLifecycle::TakeReadySession() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (!m_State.trackOpen || !m_State.sessionIdKnown ||
      m_State.tokenIssued) {
    return std::nullopt;
  }
  m_State.token = m_Sessions.Open(m_State.sessionId);
  m_State.tokenIssued = true;
  return m_State.token;
}

bool AudioEmssTrackLifecycle::IsReady(
    const Registration& registration) const {
  std::lock_guard<std::mutex> lock(m_Mutex);
  return registration.generation != 0 &&
      registration.generation == m_State.registration.generation &&
      m_State.trackOpen && m_State.sessionIdKnown &&
      m_State.tokenIssued && m_State.token &&
      m_Sessions.Accepts(*m_State.token);
}

bool AudioEmssTrackLifecycle::IsCurrent(
    const AudioTranscodeSessionToken& token) const {
  return m_Sessions.Accepts(token);
}

void AudioEmssTrackLifecycle::Invalidate() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_Sessions.CloseCurrent();
  m_State = State{};
}
