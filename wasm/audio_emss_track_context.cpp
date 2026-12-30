#include "audio_emss_track_context.hpp"

#include <utility>

AudioEmssTrackContext::AudioEmssTrackContext(
    uint64_t generation, int32_t sessionId, uint32_t diagnosticSessionToken,
    std::shared_ptr<void> trackAndListener)
    : m_State(std::make_shared<State>(generation, sessionId,
                                      diagnosticSessionToken,
                                      std::move(trackAndListener))) {}

AudioEmssTrackContext::DeliveryLease
AudioEmssTrackContext::AcquireDelivery() const {
  auto state = m_State;
  if (!state) return {};
  std::lock_guard<std::mutex> lock(state->mutex);
  if (!state->valid || !state->trackAndListener) return {};
  return DeliveryLease(std::move(state));
}

void AudioEmssTrackContext::Invalidate() {
  auto state = m_State;
  if (!state) return;
  std::lock_guard<std::mutex> lock(state->mutex);
  state->valid = false;
  // Keep the resource in State. An in-flight lease owns State and therefore
  // retains the track/listener until the callback has returned.
}

bool AudioEmssTrackContext::IsValid() const {
  auto state = m_State;
  if (!state) return false;
  std::lock_guard<std::mutex> lock(state->mutex);
  return state->valid && static_cast<bool>(state->trackAndListener);
}

uint64_t AudioEmssTrackContext::DeliveryLease::Generation() const {
  return m_State ? m_State->generation : 0;
}

int32_t AudioEmssTrackContext::DeliveryLease::SessionId() const {
  return m_State ? m_State->sessionId : 0;
}

uint32_t AudioEmssTrackContext::DeliveryLease::DiagnosticSessionToken() const {
  return m_State ? m_State->diagnosticSessionToken : 0;
}

bool AudioEmssTrackContext::DeliveryLease::OwnsResource(
    const void* resource) const {
  return m_State && resource != nullptr &&
      m_State->trackAndListener.get() == resource;
}
