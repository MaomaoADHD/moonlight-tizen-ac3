#include "audio_transcode_session.hpp"

#include <utility>

AudioTranscodeSessionToken AudioTranscodeSessionCoordinator::Open(
    uint64_t emssSessionId) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (m_CurrentValidity) {
    m_CurrentValidity->store(false, std::memory_order_release);
  }

  AudioTranscodeSessionToken token;
  token.generation = m_NextGeneration++;
  token.emssSessionId = emssSessionId;
  token.valid = std::make_shared<std::atomic<bool>>(true);
  m_CurrentGeneration = token.generation;
  m_CurrentValidity = token.valid;
  return token;
}

bool AudioTranscodeSessionCoordinator::Close(
    const AudioTranscodeSessionToken& token) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (!token.valid || token.generation != m_CurrentGeneration ||
      token.valid != m_CurrentValidity) {
    return false;
  }

  token.valid->store(false, std::memory_order_release);
  m_CurrentGeneration = 0;
  m_CurrentValidity.reset();
  return true;
}

void AudioTranscodeSessionCoordinator::CloseCurrent() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (m_CurrentValidity) {
    m_CurrentValidity->store(false, std::memory_order_release);
    m_CurrentValidity.reset();
  }
  m_CurrentGeneration = 0;
}

bool AudioTranscodeSessionCoordinator::IsCurrent(
    const AudioTranscodeSessionToken& token) const {
  if (!token.valid || !token.valid->load(std::memory_order_acquire)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(m_Mutex);
  return token.generation != 0 &&
      token.generation == m_CurrentGeneration &&
      token.valid == m_CurrentValidity &&
      token.valid->load(std::memory_order_acquire);
}

bool AudioTranscodeSessionCoordinator::Accepts(
    const AudioTranscodeSessionToken& token) const {
  return IsCurrent(token);
}

uint64_t AudioTranscodeSessionCoordinator::CurrentGeneration() const {
  std::lock_guard<std::mutex> lock(m_Mutex);
  return m_CurrentGeneration;
}
