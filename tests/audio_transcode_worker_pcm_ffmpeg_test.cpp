#include "opus_pcm_transcode_processor.hpp"

extern "C" {
#include <opus_multistream.h>
}

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

static std::mutex g_UpmixCompletionMutex;
static std::vector<std::pair<uint64_t, bool>> g_UpmixCompletions;
static OpusPcmTranscodeControl* g_StaleControlForRollback = nullptr;

void AudDecCompleteSurroundUpmixRequest(uint64_t requestToken, bool success) {
  if (requestToken == 103 && !success && g_StaleControlForRollback) {
    g_StaleControlForRollback->RequestUpmixEnabled(false, 0, 0, 0);
  }
  std::lock_guard<std::mutex> lock(g_UpmixCompletionMutex);
  g_UpmixCompletions.emplace_back(requestToken, success);
}

namespace {
constexpr int kRate = 48000;
constexpr int kSamples = 960;

struct Fixture {
  OpusPcmTranscodeProcessor::Configuration config;
  std::vector<std::vector<uint8_t>> packets;
};

Fixture MakeFixture(int count) {
  Fixture fixture;
  fixture.config.sampleRate = kRate;
  fixture.config.inputChannels = 6;
  fixture.config.outputChannels = 6;
  fixture.config.streams = 4;
  fixture.config.coupledStreams = 2;
  fixture.config.outputLayout = DolbyOpusOutputLayout::FiveOne;
  for (int i = 0; i < 6; ++i) fixture.config.mapping[i] = static_cast<uint8_t>(i);

  int error = OPUS_OK;
  OpusMSEncoder* encoder = opus_multistream_encoder_create(
    kRate, 6, 4, 2, fixture.config.mapping, OPUS_APPLICATION_AUDIO, &error);
  assert(encoder != nullptr && error == OPUS_OK);
  std::vector<float> pcm(static_cast<size_t>(kSamples) * 6);
  std::vector<unsigned char> encoded(8192);
  for (int frame = 0; frame < count; ++frame) {
    for (int sample = 0; sample < kSamples; ++sample) {
      for (int channel = 0; channel < 6; ++channel) {
        const double phase = (frame * kSamples + sample) *
          (180.0 + channel * 73.0) * 6.283185307179586 / kRate;
        pcm[static_cast<size_t>(sample) * 6 + channel] =
          static_cast<float>(0.12 * std::sin(phase));
      }
    }
    const int size = opus_multistream_encode_float(
      encoder, pcm.data(), kSamples, encoded.data(),
      static_cast<opus_int32>(encoded.size()));
    assert(size > 0);
    fixture.packets.emplace_back(encoded.begin(), encoded.begin() + size);
  }
  opus_multistream_encoder_destroy(encoder);
  return fixture;
}
}

int main() {
  auto fixture = MakeFixture(30);
  auto control = std::make_shared<OpusPcmTranscodeControl>();
  std::mutex mutex;
  std::vector<AudioTranscodeOutput> delivered;
  std::thread::id workerThread;
  AudioTranscodeWorker::Limits limits;
  limits.inputMaxAge = 100ms;
  limits.inputPacketDuration = 20ms;

  AudioTranscodeWorker worker(
    std::make_unique<OpusPcmTranscodeProcessor>(fixture.config, control),
    [&](AudioTranscodeOutput&& packet) {
      if (workerThread == std::thread::id{}) workerThread = std::this_thread::get_id();
      assert(workerThread == std::this_thread::get_id());
      assert((packet.sessionId == 0x1234 && packet.generation == 9) ||
             (packet.sessionId == 0x1235 && packet.generation == 10));
      assert(packet.durationUs > 0);
      assert(!packet.data.empty());
      assert(packet.data.size() % (6 * sizeof(int16_t)) == 0);
      std::lock_guard<std::mutex> lock(mutex);
      delivered.push_back(std::move(packet));
      return true;
    }, limits);

  assert(worker.Start());
  for (size_t i = 0; i < fixture.packets.size(); ++i) {
    AudioTranscodeInput input;
    input.data = fixture.packets[i];
    input.ptsUs = static_cast<int64_t>(i % 15) * 20000;
    input.sessionId = i < 15 ? 0x1234 : 0x1235;
    input.generation = i < 15 ? 9 : 10;
    input.arrivedAt = AudioTranscodeWorker::Clock::now();
    assert(worker.Submit(std::move(input)));
    std::this_thread::sleep_for(20ms);
    if (i == 8) control->RequestUpmixEnabled(true, 101, 0x1234, 9);
    if (i == 20) control->RequestUpmixEnabled(false, 102, 0x1235, 10);
  }
  std::this_thread::sleep_for(100ms);
  worker.Stop();
  worker.WaitForRetirement();

  assert(!delivered.empty());
  const auto stats = worker.GetStatistics();
  assert(stats.processingFailures == 0);
  assert(stats.generationResets == 1);
  assert(stats.generationResetFailures == 0);
  assert(stats.outputDelivered == delivered.size());
  assert(stats.outputProduced == delivered.size());

  // A blocked EMSS append must not make the next, newly received PCM packet
  // inherit the previous packet's age after its samples were already emitted.
  std::atomic<bool> appendEntered{false}, releaseAppend{false};
  std::atomic<int> appendCount{0};
  AudioTranscodeWorker blockedWorker(
    std::make_unique<OpusPcmTranscodeProcessor>(fixture.config,
      std::make_shared<OpusPcmTranscodeControl>()),
    [&](AudioTranscodeOutput&& packet) {
      assert(!packet.data.empty());
      if (!appendEntered.exchange(true, std::memory_order_acq_rel)) {
        while (!releaseAppend.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
      }
      ++appendCount;
      return true;
    }, limits);
  assert(blockedWorker.Start());
  AudioTranscodeInput first;
  first.data = fixture.packets[0];
  first.ptsUs = 0;
  first.sessionId = 0x2234;
  first.generation = 19;
  first.arrivedAt = AudioTranscodeWorker::Clock::now();
  assert(blockedWorker.Submit(std::move(first)));
  const auto appendDeadline = AudioTranscodeWorker::Clock::now() + 2s;
  while (!appendEntered.load(std::memory_order_acquire) &&
         AudioTranscodeWorker::Clock::now() < appendDeadline) {
    std::this_thread::yield();
  }
  assert(appendEntered.load(std::memory_order_acquire));
  std::this_thread::sleep_for(120ms);
  AudioTranscodeInput second;
  second.data = fixture.packets[1];
  second.ptsUs = 20000;
  second.sessionId = 0x2234;
  second.generation = 19;
  second.arrivedAt = AudioTranscodeWorker::Clock::now();
  assert(blockedWorker.Submit(std::move(second)));
  releaseAppend.store(true, std::memory_order_release);
  const auto deliveryDeadline = AudioTranscodeWorker::Clock::now() + 2s;
  while (appendCount.load() < 2 &&
         AudioTranscodeWorker::Clock::now() < deliveryDeadline) {
    std::this_thread::yield();
  }
  assert(appendCount.load() == 2);
  blockedWorker.Stop();
  blockedWorker.WaitForRetirement();
  assert(blockedWorker.GetStatistics().outputDroppedAge == 0);
  {
    std::lock_guard<std::mutex> lock(g_UpmixCompletionMutex);
    assert(std::find(g_UpmixCompletions.begin(), g_UpmixCompletions.end(),
      std::make_pair(uint64_t{101}, true)) != g_UpmixCompletions.end());
    assert(std::find(g_UpmixCompletions.begin(), g_UpmixCompletions.end(),
      std::make_pair(uint64_t{102}, true)) != g_UpmixCompletions.end());
  }
  // A PCM upmix request must not survive an EMSS track reopen.
  auto staleControl = std::make_shared<OpusPcmTranscodeControl>();
  g_StaleControlForRollback = staleControl.get();
  staleControl->RequestUpmixEnabled(true, 103, 0x1234, 9);
  AudioTranscodeWorker staleWorker(
    std::make_unique<OpusPcmTranscodeProcessor>(fixture.config, staleControl),
    [](AudioTranscodeOutput&& packet) { return !packet.data.empty(); }, limits);
  assert(staleWorker.Start());
  AudioTranscodeInput reopenedInput;
  reopenedInput.data = fixture.packets[0];
  reopenedInput.ptsUs = 0;
  reopenedInput.sessionId = 0x1235;
  reopenedInput.generation = 10;
  reopenedInput.arrivedAt = AudioTranscodeWorker::Clock::now();
  assert(staleWorker.Submit(std::move(reopenedInput)));
  std::this_thread::sleep_for(100ms);
  staleWorker.Stop();
  staleWorker.WaitForRetirement();
  g_StaleControlForRollback = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_UpmixCompletionMutex);
    assert(std::find(g_UpmixCompletions.begin(), g_UpmixCompletions.end(),
      std::make_pair(uint64_t{103}, false)) != g_UpmixCompletions.end());
  }
  return 0;
}
