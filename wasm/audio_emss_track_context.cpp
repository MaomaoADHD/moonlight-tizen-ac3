#include "audio_emss_track_context.hpp"

#include <utility>

AudioEmssTrackContext::AudioEmssTrackContext(
    uint64_t generation, uint64_t sessionId,
    std::shared_ptr<void> trackAndListener)
    : m_State(std::make_shared<State>(generation, sessionId,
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

uint64_t AudioEmssTrackContext::DeliveryLease::SessionId() const {
  return m_State ? m_State->sessionId : 0;
}
