#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

// Shared lifetime for one live EMSS track. The resource bundle must own both
// ElementaryMediaTrack and its listener. This class has no packet queue:
// AcquireDelivery() grants a short-lived lease for one direct EMSS call.
class AudioEmssTrackContext {
private:
  struct State;

public:
  class DeliveryLease {
  public:
    DeliveryLease() = default;
    explicit operator bool() const { return static_cast<bool>(m_State); }
    uint64_t Generation() const;
    int32_t SessionId() const;
    uint32_t DiagnosticSessionToken() const;
    bool OwnsResource(const void* resource) const;

  private:
    friend class AudioEmssTrackContext;
    explicit DeliveryLease(std::shared_ptr<State> state)
        : m_State(std::move(state)) {}
    std::shared_ptr<State> m_State;
  };

  AudioEmssTrackContext(uint64_t generation, int32_t sessionId,
                        uint32_t diagnosticSessionToken,
                        std::shared_ptr<void> trackAndListener);
  AudioEmssTrackContext(const AudioEmssTrackContext&) = delete;
  AudioEmssTrackContext& operator=(const AudioEmssTrackContext&) = delete;

  // Linearizes admission against Invalidate(). A successful lease keeps the
  // track/listener bundle alive until the direct AppendPacket call returns.
  DeliveryLease AcquireDelivery() const;

  // Non-blocking logical close. Calls already holding a lease may finish;
  // no new call can acquire a lease after this method returns.
  void Invalidate();
  bool IsValid() const;

private:
  struct State {
    State(uint64_t generationValue, int32_t sessionValue,
          uint32_t diagnosticSessionTokenValue, std::shared_ptr<void> resource)
        : generation(generationValue), sessionId(sessionValue),
          diagnosticSessionToken(diagnosticSessionTokenValue),
          trackAndListener(std::move(resource)) {}
    mutable std::mutex mutex;
    const uint64_t generation;
    const int32_t sessionId;
    const uint32_t diagnosticSessionToken;
    bool valid = true;
    std::shared_ptr<void> trackAndListener;
  };

  std::shared_ptr<State> m_State;
};
