#pragma once

#include <chrono>
#include <cstdint>
#include <thread>

class VideoPacketRateLimiter {
 public:
  using Clock = std::chrono::steady_clock;

  void Reset(uint32_t fps) {
    m_Interval = fps > 0
      ? std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1.0 / fps))
      : Clock::duration::zero();
    m_HasNextDelivery = false;
    m_NextDelivery = Clock::time_point{};
  }

  // Wait only when this callback arrives before the next permitted delivery.
  // The deadline is rebased on the actual delivery time, so late frames do
  // not create catch-up delays or a queued schedule.
  void WaitForNextDelivery() {
    if (m_Interval <= Clock::duration::zero()) {
      return;
    }

    const auto now = Clock::now();
    if (m_HasNextDelivery && now < m_NextDelivery) {
      std::this_thread::sleep_until(m_NextDelivery);
    }

    m_NextDelivery = Clock::now() + m_Interval;
    m_HasNextDelivery = true;
  }

 private:
  Clock::duration m_Interval = Clock::duration::zero();
  Clock::time_point m_NextDelivery{};
  bool m_HasNextDelivery = false;
};
