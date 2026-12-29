#include "video_packet_rate_limiter.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <thread>

using Clock = std::chrono::steady_clock;

static bool Check(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    return false;
  }
  return true;
}

int main() {
  VideoPacketRateLimiter limiter;
  limiter.Reset(100); // 10 ms minimum interval.

  auto start = Clock::now();
  limiter.WaitForNextDelivery();
  const auto firstDelivery = Clock::now();
  limiter.WaitForNextDelivery();
  const auto secondDelivery = Clock::now();

  const auto burstInterval = std::chrono::duration_cast<std::chrono::milliseconds>(
    secondDelivery - firstDelivery);
  if (!Check(burstInterval >= std::chrono::milliseconds(9),
             "A burst was not rate-limited")) {
    return 1;
  }

  // A late packet must pass immediately and rebase the next interval.
  std::this_thread::sleep_for(std::chrono::milliseconds(25));
  const auto lateArrival = Clock::now();
  limiter.WaitForNextDelivery();
  const auto lateDelivery = Clock::now();
  if (!Check(lateDelivery - lateArrival < std::chrono::milliseconds(5),
             "A late packet was unnecessarily delayed")) {
    return 1;
  }

  // The next burst packet is measured from the late delivery, not an old
  // schedule; there is no catch-up/alignment behavior.
  const auto beforeNextBurst = Clock::now();
  limiter.WaitForNextDelivery();
  const auto afterNextBurst = Clock::now();
  if (!Check(afterNextBurst - beforeNextBurst >= std::chrono::milliseconds(9),
             "The interval was not rebased after a late packet")) {
    return 1;
  }

  // Reset must make the first packet of a new session immediate.
  limiter.Reset(100);
  const auto beforeResetDelivery = Clock::now();
  limiter.WaitForNextDelivery();
  const auto afterResetDelivery = Clock::now();
  if (!Check(afterResetDelivery - beforeResetDelivery < std::chrono::milliseconds(5),
             "The first packet after reset was delayed")) {
    return 1;
  }

  // A zero FPS value disables the limiter rather than blocking delivery.
  limiter.Reset(0);
  const auto beforeDisabledDelivery = Clock::now();
  limiter.WaitForNextDelivery();
  const auto afterDisabledDelivery = Clock::now();
  if (!Check(afterDisabledDelivery - beforeDisabledDelivery < std::chrono::milliseconds(5),
             "A disabled limiter delayed delivery")) {
    return 1;
  }

  (void)start;
  std::cout << "Video packet rate limiter tests passed\n";
  return 0;
}
