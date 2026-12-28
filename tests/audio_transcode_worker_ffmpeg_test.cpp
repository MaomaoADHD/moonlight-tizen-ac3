#include "opus_dolby_transcode_processor.hpp"
#include "surround_upmix.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <opus_multistream.h>
}

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <time.h>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

static std::mutex g_UpmixCompletionMutex;
static std::vector<std::pair<uint64_t, bool>> g_UpmixCompletions;
static OpusDolbyTranscodeControl* g_StaleControlForRollback = nullptr;
static OpusDolbyTranscodeControl* g_FirstAttemptControl = nullptr;
static std::atomic<int> g_UpmixTestPhase{0};

void AudDecCompleteSurroundUpmixRequest(uint64_t requestToken, bool success) {
  // Model the UI's first-attempt timeout rollback after the first transition
  // has reached the processing path. The next worker iteration must apply
  // the rollback before a later retry is issued.
  if (requestToken == 101 && success && g_FirstAttemptControl) {
    g_FirstAttemptControl->RequestUpmixEnabled(false, 102, kSessionId, 42);
    g_UpmixTestPhase.store(1, std::memory_order_release);
    success = false;
  }
  if (requestToken == 103 && !success && g_StaleControlForRollback) {
    g_StaleControlForRollback->RequestUpmixEnabled(false, 0, 0, 0);
  }
  std::lock_guard<std::mutex> lock(g_UpmixCompletionMutex);
  g_UpmixCompletions.emplace_back(requestToken, success);
}

namespace {
constexpr int kSampleRate = 48000;
constexpr int kSamplesPerPacket = 240;
constexpr uint64_t kSessionId = 0x12345678;

struct ProcessTiming {
  int64_t wallUs = 0;
  int64_t threadCpuUs = 0;
  bool upmixRequested = false;
  bool processSucceeded = false;
  size_t outputPackets = 0;
  uint64_t graphBuildUs = 0;
  uint64_t graphConfigUs = 0;
  uint64_t frameSetupUs = 0;
  uint64_t sourceSubmitUs = 0;
  uint64_t drainUs = 0;
  uint64_t filterOutputFrames = 0;
  uint64_t filterOutputSamples = 0;
  uint64_t filterInitializeCalls = 0;
  uint64_t filterInitializeFailures = 0;
  int filterInitializeError = 0;
  int filterSourceResult = 0;
  int filterSinkResult = 0;
  bool upmixStateApplied = false;
  bool effectiveUpmixEnabled = false;
  int upmixTestPhase = 0;
  uint64_t generation = 0;
};

struct Audit {
  std::thread::id initialize;
  std::thread::id process;
  std::thread::id cleanup;
  std::thread::id destroy;
  std::thread::id delivery;
  std::atomic<int> processCalls{0};
  std::atomic<bool> upmixRequested{false};
  std::atomic<int64_t> request101IssuedAtNs{0};
  std::atomic<int64_t> request101ProcessStartDelayUs{-1};
  std::atomic<int64_t> request101AppliedDelayUs{-1};
  std::mutex timingMutex;
  std::vector<ProcessTiming> timings;
};

int64_t SteadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count();
}

int64_t ThreadCpuNowUs() {
#if defined(__EMSCRIPTEN__)
  // Emscripten's Node.js pthread runtime does not expose a per-thread CPU
  // clock. Keep wall-clock measurements, which are the relevant metric for
  // detecting multi-second stalls, and report CPU time as unavailable (zero).
  return 0;
#else
  timespec value{};
  assert(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value) == 0);
  return static_cast<int64_t>(value.tv_sec) * 1000000LL +
    static_cast<int64_t>(value.tv_nsec) / 1000LL;
#endif
}

class AuditedProcessor final : public AudioTranscodeProcessor {
public:
  AuditedProcessor(std::unique_ptr<AudioTranscodeProcessor> inner,
                   std::shared_ptr<Audit> audit)
      : inner_(std::move(inner)), audit_(std::move(audit)) {}

  ~AuditedProcessor() override {
    audit_->destroy = std::this_thread::get_id();
  }

  bool Initialize() override {
    audit_->initialize = std::this_thread::get_id();
    return inner_->Initialize();
  }

  bool Process(const AudioTranscodeInput& input,
               std::vector<AudioTranscodeOutput>& output) override {
    audit_->process = std::this_thread::get_id();
    ++audit_->processCalls;
    auto* dolby = dynamic_cast<OpusDolbyTranscodeProcessor*>(inner_.get());
    const uint64_t requestTokenAtStart = dolby != nullptr
      ? dolby->GetControl()->GetRequestToken() : 0;
    if (requestTokenAtStart == 101) {
      const int64_t issuedAt = audit_->request101IssuedAtNs.load(std::memory_order_acquire);
      if (issuedAt > 0) {
        const int64_t delayUs = (SteadyNowNs() - issuedAt) / 1000;
        int64_t expected = -1;
        audit_->request101ProcessStartDelayUs.compare_exchange_strong(
          expected, delayUs, std::memory_order_acq_rel);
      }
    }
    const auto wallStart = std::chrono::steady_clock::now();
    const int64_t cpuStart = ThreadCpuNowUs();
    const bool success = inner_->Process(input, output);
    const size_t outputPackets = output.size();
    const int64_t cpuEnd = ThreadCpuNowUs();
    const auto wallEnd = std::chrono::steady_clock::now();
    ProcessTiming timing;
    timing.wallUs = std::chrono::duration_cast<std::chrono::microseconds>(
      wallEnd - wallStart).count();
    timing.threadCpuUs = cpuEnd - cpuStart;
    timing.upmixRequested =
      audit_->upmixRequested.load(std::memory_order_acquire);
    timing.processSucceeded = success;
    timing.outputPackets = outputPackets;
    timing.generation = input.generation;
#if defined(MOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS)
    if (dolby != nullptr) {
      const auto& filter = dolby->GetUpmixFilterDiagnosticsForTest();
      timing.graphBuildUs = filter.graphBuildUs;
      timing.graphConfigUs = filter.graphConfigUs;
      timing.frameSetupUs = filter.frameSetupUs;
      timing.sourceSubmitUs = filter.sourceSubmitUs;
      timing.drainUs = filter.drainUs;
      timing.filterOutputFrames = filter.outputFrames;
      timing.filterOutputSamples = filter.outputSamples;
      timing.filterInitializeCalls = filter.initializeCalls;
      timing.filterInitializeFailures = filter.initializeFailures;
      timing.filterInitializeError = filter.lastInitializeError;
      timing.filterSourceResult = filter.lastSourceResult;
      timing.filterSinkResult = filter.lastSinkResult;
      timing.upmixStateApplied = dolby->WasUpmixStateAppliedForTest();
      timing.effectiveUpmixEnabled = dolby->IsUpmixEffectivelyEnabledForTest();
      timing.upmixTestPhase = g_UpmixTestPhase.load(std::memory_order_acquire);
      if (requestTokenAtStart == 101 && timing.upmixStateApplied) {
        const int64_t issuedAt = audit_->request101IssuedAtNs.load(std::memory_order_acquire);
        if (issuedAt > 0) {
          const int64_t delayUs = (SteadyNowNs() - issuedAt) / 1000;
          int64_t expected = -1;
          audit_->request101AppliedDelayUs.compare_exchange_strong(
            expected, delayUs, std::memory_order_acq_rel);
        }
      }
    }
#endif
    {
      std::lock_guard<std::mutex> lock(audit_->timingMutex);
      audit_->timings.push_back(timing);
    }
    return success;
  }

  void Cleanup() override {
    audit_->cleanup = std::this_thread::get_id();
    inner_->Cleanup();
  }

private:
  std::unique_ptr<AudioTranscodeProcessor> inner_;
  std::shared_ptr<Audit> audit_;
};

struct Fixture {
  OpusDolbyTranscodeProcessor::Configuration configuration;
  std::vector<std::vector<uint8_t>> packets;
};

Fixture MakeFixture(int packetCount) {
  Fixture fixture;
  auto& config = fixture.configuration.opus;
  config.sampleRate = kSampleRate;
  config.channelCount = 6;
  config.streams = 4;
  config.coupledStreams = 2;
  config.samplesPerFrame = kSamplesPerPacket;
  for (int channel = 0; channel < 6; ++channel) {
    config.mapping[channel] = static_cast<unsigned char>(channel);
  }
  fixture.configuration.outputChannels = 6;
  fixture.configuration.useBackSurround = false;
  fixture.configuration.eac3 = true;

  int error = OPUS_OK;
  OpusMSEncoder* encoder = opus_multistream_encoder_create(
      kSampleRate, 6, config.streams, config.coupledStreams,
      config.mapping, OPUS_APPLICATION_AUDIO, &error);
  assert(encoder != nullptr && error == OPUS_OK);

  std::vector<float> pcm(static_cast<size_t>(kSamplesPerPacket) * 6);
  std::vector<unsigned char> encoded(8192);
  fixture.packets.reserve(static_cast<size_t>(packetCount));
  for (int frame = 0; frame < packetCount; ++frame) {
    for (int sample = 0; sample < kSamplesPerPacket; ++sample) {
      for (int channel = 0; channel < 6; ++channel) {
        const double frequency = 180.0 + channel * 73.0;
        const double phase = (static_cast<int64_t>(frame) * kSamplesPerPacket + sample) *
            frequency * 6.283185307179586 / kSampleRate;
        pcm[static_cast<size_t>(sample) * 6 + channel] =
            static_cast<float>(0.12 * std::sin(phase));
      }
    }
    const int size = opus_multistream_encode_float(
        encoder, pcm.data(), kSamplesPerPacket, encoded.data(),
        static_cast<opus_int32>(encoded.size()));
    assert(size > 0);
    fixture.packets.emplace_back(encoded.begin(), encoded.begin() + size);
  }
  opus_multistream_encoder_destroy(encoder);
  return fixture;
}

void MeasureStandaloneSurroundFilter(bool eagerInitialization) {
  SurroundUpmixFilter filter;
  filter.SetOutputLayout(AV_CH_LAYOUT_5POINT1);

  AVFrame* input = av_frame_alloc();
  assert(input != nullptr);
  input->format = AV_SAMPLE_FMT_FLTP;
  input->sample_rate = kSampleRate;
  input->nb_samples = kSamplesPerPacket;
  assert(av_channel_layout_from_mask(
    &input->ch_layout, AV_CH_LAYOUT_5POINT1_BACK) >= 0);
  assert(av_frame_get_buffer(input, 0) >= 0);

  int64_t prepareWallUs = 0;
  int64_t prepareCpuUs = 0;
  if (eagerInitialization) {
    const auto wallStart = std::chrono::steady_clock::now();
    const int64_t cpuStart = ThreadCpuNowUs();
    assert(filter.PrepareForTest(input));
    prepareCpuUs = ThreadCpuNowUs() - cpuStart;
    prepareWallUs = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - wallStart).count();
  }

  int64_t firstProcessWallUs = 0;
  int64_t firstProcessCpuUs = 0;
  int64_t maxSteadyWallUs = 0;
  int64_t maxSteadyCpuUs = 0;
  uint64_t firstOutputFrames = 0;
  uint64_t firstOutputSamples = 0;
  uint64_t totalOutputFrames = 0;
  uint64_t totalOutputSamples = 0;
  for (int packet = 0; packet < 40; ++packet) {
    assert(av_frame_make_writable(input) >= 0);
    for (int channel = 0; channel < 6; ++channel) {
      auto* samples = reinterpret_cast<float*>(input->extended_data[channel]);
      for (int sample = 0; sample < kSamplesPerPacket; ++sample) {
        samples[sample] = static_cast<float>(
          0.08 * std::sin((packet * kSamplesPerPacket + sample) *
            (180.0 + channel * 31.0) * 6.283185307179586 / kSampleRate));
      }
    }

    const auto wallStart = std::chrono::steady_clock::now();
    const int64_t cpuStart = ThreadCpuNowUs();
    const bool success = filter.Process(
      input, [](AVFrame*, int) { return true; });
    const int64_t cpuEnd = ThreadCpuNowUs();
    const auto wallEnd = std::chrono::steady_clock::now();
    assert(success);
    const int64_t wallUs =
      std::chrono::duration_cast<std::chrono::microseconds>(
        wallEnd - wallStart).count();
    const int64_t cpuUs = cpuEnd - cpuStart;
    const auto& current = filter.GetDiagnostics();
    if (packet == 0) {
      firstProcessWallUs = wallUs;
      firstProcessCpuUs = cpuUs;
      firstOutputFrames = current.outputFrames;
      firstOutputSamples = current.outputSamples;
    } else {
      maxSteadyWallUs = std::max(maxSteadyWallUs, wallUs);
      maxSteadyCpuUs = std::max(maxSteadyCpuUs, cpuUs);
    }
    totalOutputFrames = current.outputFrames;
    totalOutputSamples = current.outputSamples;
  }

  const auto flushWallStart = std::chrono::steady_clock::now();
  const int64_t flushCpuStart = ThreadCpuNowUs();
  assert(filter.Flush([](AVFrame*, int) { return true; }));
  const int64_t flushCpuEnd = ThreadCpuNowUs();
  const auto flushWallEnd = std::chrono::steady_clock::now();
  const int64_t flushWallUs =
    std::chrono::duration_cast<std::chrono::microseconds>(
      flushWallEnd - flushWallStart).count();
  const auto diagnostics = filter.GetDiagnostics();
  assert(diagnostics.initializeCalls == 1);
  assert(diagnostics.initializeFailures == 0);
  assert(diagnostics.outputSamples > 0);
  av_frame_free(&input);

  std::printf(
    "SURROUND-FILTER-DIAGNOSTIC mode=%s us: prepare(wall=%lld cpu=%lld); "
    "graph(build=%llu config=%llu frame-setup=%llu); "
    "first-process(wall=%lld cpu=%lld output-frames=%llu output-samples=%llu); "
    "steady(max-wall=%lld max-cpu=%lld); drain-total=%llu "
    "output-total(frames=%llu samples=%llu); flush(wall=%lld cpu=%lld) "
    "init(calls=%llu failures=%llu error=%d)\n",
    eagerInitialization ? "eager" : "lazy",
    static_cast<long long>(prepareWallUs),
    static_cast<long long>(prepareCpuUs),
    static_cast<unsigned long long>(diagnostics.graphBuildUs),
    static_cast<unsigned long long>(diagnostics.graphConfigUs),
    static_cast<unsigned long long>(diagnostics.frameSetupUs),
    static_cast<long long>(firstProcessWallUs),
    static_cast<long long>(firstProcessCpuUs),
    static_cast<unsigned long long>(firstOutputFrames),
    static_cast<unsigned long long>(firstOutputSamples),
    static_cast<long long>(maxSteadyWallUs),
    static_cast<long long>(maxSteadyCpuUs),
    static_cast<unsigned long long>(diagnostics.drainUs),
    static_cast<unsigned long long>(totalOutputFrames),
    static_cast<unsigned long long>(totalOutputSamples),
    static_cast<long long>(flushWallUs),
    static_cast<long long>(flushCpuEnd - flushCpuStart),
    static_cast<unsigned long long>(diagnostics.initializeCalls),
    static_cast<unsigned long long>(diagnostics.initializeFailures),
    diagnostics.lastInitializeError);
}
int DecodeEac3(const std::vector<std::vector<uint8_t>>& packets) {
  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_EAC3);
  assert(codec != nullptr);
  AVCodecContext* context = avcodec_alloc_context3(codec);
  AVFrame* frame = av_frame_alloc();
  AVPacket* packet = av_packet_alloc();
  assert(context != nullptr && frame != nullptr && packet != nullptr);
  assert(avcodec_open2(context, codec, nullptr) >= 0);

  int decodedFrames = 0;
  auto drain = [&]() {
    for (;;) {
      const int result = avcodec_receive_frame(context, frame);
      if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) break;
      assert(result >= 0);
      assert(frame->nb_samples > 0);
      ++decodedFrames;
      av_frame_unref(frame);
    }
  };

  for (const auto& encoded : packets) {
    assert(av_new_packet(packet, static_cast<int>(encoded.size())) >= 0);
    std::memcpy(packet->data, encoded.data(), encoded.size());
    const int result = avcodec_send_packet(context, packet);
    av_packet_unref(packet);
    assert(result >= 0);
    drain();
  }
  assert(avcodec_send_packet(context, nullptr) >= 0);
  drain();

  av_packet_free(&packet);
  av_frame_free(&frame);
  avcodec_free_context(&context);
  return decodedFrames;
}
} // namespace

int main() {
  MeasureStandaloneSurroundFilter(false);
  MeasureStandaloneSurroundFilter(true);
  Fixture fixture = MakeFixture(600);
  auto audit = std::make_shared<Audit>();
  auto control = std::make_shared<OpusDolbyTranscodeControl>();
  auto processor = std::make_unique<OpusDolbyTranscodeProcessor>(
      fixture.configuration, control);
  std::unique_ptr<AudioTranscodeProcessor> audited =
      std::make_unique<AuditedProcessor>(std::move(processor), audit);

  std::mutex outputMutex;
  std::vector<std::vector<uint8_t>> delivered;
  AudioTranscodeWorker::Limits limits;
  limits.inputMaxPackets = 64;
  limits.inputMaxAge = 100ms;

  AudioTranscodeWorker worker(
      std::move(audited),
      [&](AudioTranscodeOutput&& packet) {
        audit->delivery = std::this_thread::get_id();
        assert((packet.generation == 42 && packet.sessionId == kSessionId) ||
               (packet.generation == 43 && packet.sessionId == kSessionId + 1));
        assert(packet.durationUs == 32000);
        std::lock_guard<std::mutex> lock(outputMutex);
        delivered.push_back(std::move(packet.data));
        return true;
      }, limits);

  g_FirstAttemptControl = control.get();
  assert(worker.Start());
  for (size_t i = 0; i < fixture.packets.size(); ++i) {
    AudioTranscodeInput input;
    input.data = fixture.packets[i];
    input.ptsUs = static_cast<int64_t>(i) * 5000;
    input.sessionId = i < 550 ? kSessionId : kSessionId + 1;
    input.generation = i < 550 ? 42 : 43;
    input.arrivedAt = AudioTranscodeWorker::Clock::now();
    assert(worker.Submit(std::move(input)));
    std::this_thread::sleep_for(5ms);
    if (i == 99) {
      audit->upmixRequested.store(true, std::memory_order_release);
      audit->request101IssuedAtNs.store(SteadyNowNs(), std::memory_order_release);
      control->RequestUpmixEnabled(true, 101, kSessionId, 42);
    }
    if (i == 299) {
      audit->upmixRequested.store(true, std::memory_order_release);
      g_UpmixTestPhase.store(2, std::memory_order_release);
      control->RequestUpmixEnabled(true, 104, kSessionId, 42);
    }
  }
  std::this_thread::sleep_for(100ms);
  worker.Stop();
  worker.WaitForRetirement();

  assert(audit->initialize != std::thread::id{});
  assert(audit->initialize == audit->process);
  assert(audit->initialize == audit->cleanup);
  assert(audit->initialize == audit->destroy);
  assert(audit->delivery != std::thread::id{});
  assert(audit->delivery == audit->initialize);
  assert(audit->processCalls > 0);
  assert(audit->request101ProcessStartDelayUs.load(std::memory_order_acquire) >= 0);
  assert(audit->request101AppliedDelayUs.load(std::memory_order_acquire) >=
    audit->request101ProcessStartDelayUs.load(std::memory_order_acquire));

  {
    std::lock_guard<std::mutex> lock(audit->timingMutex);
    int64_t maxBeforeWall = 0;
    int64_t maxBeforeCpu = 0;
    int64_t maxUpmixWall = 0;
    int64_t maxUpmixCpu = 0;
    int64_t firstUpmixWall = 0;
    int64_t firstUpmixCpu = 0;
    bool firstUpmixSucceeded = false;
    size_t firstUpmixOutputPackets = 0;
    ProcessTiming firstUpmixTiming{};
    bool sawUpmix = false;
    size_t retryUpmixOutputPackets = 0;
    size_t retryUpmixProcessCalls = 0;
    uint64_t finalFilterInitializeCalls = 0;
    uint64_t finalFilterInitializeFailures = 0;
    uint64_t sameSessionFilterInitializeCalls = 0;
    uint64_t sameSessionFilterInitializeFailures = 0;
    for (const auto& timing : audit->timings) {
      finalFilterInitializeCalls = timing.filterInitializeCalls;
      finalFilterInitializeFailures = timing.filterInitializeFailures;
      if (timing.generation == 42) {
        sameSessionFilterInitializeCalls = timing.filterInitializeCalls;
        sameSessionFilterInitializeFailures = timing.filterInitializeFailures;
      }
      if (timing.upmixTestPhase == 2 && timing.effectiveUpmixEnabled) {
        ++retryUpmixProcessCalls;
        retryUpmixOutputPackets += timing.outputPackets;
      }
      if (!timing.upmixRequested) {
        maxBeforeWall = std::max(maxBeforeWall, timing.wallUs);
        maxBeforeCpu = std::max(maxBeforeCpu, timing.threadCpuUs);
        continue;
      }
      if (!sawUpmix) {
        firstUpmixWall = timing.wallUs;
        firstUpmixCpu = timing.threadCpuUs;
        firstUpmixSucceeded = timing.processSucceeded;
        firstUpmixOutputPackets = timing.outputPackets;
        firstUpmixTiming = timing;
        sawUpmix = true;
      }
      maxUpmixWall = std::max(maxUpmixWall, timing.wallUs);
      maxUpmixCpu = std::max(maxUpmixCpu, timing.threadCpuUs);
    }
    assert(sawUpmix);
    assert(retryUpmixProcessCalls > 0);
    assert(retryUpmixOutputPackets > 0);
    std::printf(
      "PROCESS-TIMING us: bypass(max wall=%lld cpu=%lld); "
      "upmix(first wall=%lld cpu=%lld success=%d output-packets=%zu "
      "filter(applied=%d effective=%d init=%llu failures=%llu init-error=%d "
      "graph-build=%llu graph-config=%llu frame-setup=%llu source=%llu drain=%llu "
      "frames=%llu samples=%llu source-result=%d sink-result=%d), "
      "max wall=%lld cpu=%lld; timeout-2s=%d; "
      "session-filter-initializations=%llu failures=%llu; same-session-initializations=%llu failures=%llu; request-to-process-start=%lld request-to-filter-applied=%lld)\n",
      static_cast<long long>(maxBeforeWall),
      static_cast<long long>(maxBeforeCpu),
      static_cast<long long>(firstUpmixWall),
      static_cast<long long>(firstUpmixCpu),
      firstUpmixSucceeded ? 1 : 0,
      firstUpmixOutputPackets,
      firstUpmixTiming.upmixStateApplied ? 1 : 0,
      firstUpmixTiming.effectiveUpmixEnabled ? 1 : 0,
      static_cast<unsigned long long>(firstUpmixTiming.filterInitializeCalls),
      static_cast<unsigned long long>(firstUpmixTiming.filterInitializeFailures),
      firstUpmixTiming.filterInitializeError,
      static_cast<unsigned long long>(firstUpmixTiming.graphBuildUs),
      static_cast<unsigned long long>(firstUpmixTiming.graphConfigUs),
      static_cast<unsigned long long>(firstUpmixTiming.frameSetupUs),
      static_cast<unsigned long long>(firstUpmixTiming.sourceSubmitUs),
      static_cast<unsigned long long>(firstUpmixTiming.drainUs),
      static_cast<unsigned long long>(firstUpmixTiming.filterOutputFrames),
      static_cast<unsigned long long>(firstUpmixTiming.filterOutputSamples),
      firstUpmixTiming.filterSourceResult,
      firstUpmixTiming.filterSinkResult,
      static_cast<long long>(maxUpmixWall),
      static_cast<long long>(maxUpmixCpu),
      audit->request101AppliedDelayUs.load(std::memory_order_acquire) >= 2000000 ? 1 : 0,
      static_cast<unsigned long long>(finalFilterInitializeCalls),
      static_cast<unsigned long long>(finalFilterInitializeFailures),
      static_cast<unsigned long long>(sameSessionFilterInitializeCalls),
      static_cast<unsigned long long>(sameSessionFilterInitializeFailures),
      static_cast<long long>(audit->request101ProcessStartDelayUs.load(std::memory_order_acquire)),
      static_cast<long long>(audit->request101AppliedDelayUs.load(std::memory_order_acquire)));
  }

  const auto stats = worker.GetStatistics();
  assert(stats.processingFailures == 0);
  assert(stats.generationResets == 1);
  assert(stats.generationResetFailures == 0);
  assert(stats.outputProduced > 0);
  assert(stats.outputDelivered == delivered.size());
  assert(!delivered.empty());
  assert(DecodeEac3(delivered) > 0);
  {
    std::lock_guard<std::mutex> lock(g_UpmixCompletionMutex);
    assert(std::find(g_UpmixCompletions.begin(), g_UpmixCompletions.end(),
      std::make_pair(uint64_t{101}, false)) != g_UpmixCompletions.end());
    assert(std::find(g_UpmixCompletions.begin(), g_UpmixCompletions.end(),
      std::make_pair(uint64_t{102}, true)) != g_UpmixCompletions.end());
    assert(std::find(g_UpmixCompletions.begin(), g_UpmixCompletions.end(),
      std::make_pair(uint64_t{102}, true)) != g_UpmixCompletions.end());
    assert(std::find(g_UpmixCompletions.begin(), g_UpmixCompletions.end(),
      std::make_pair(uint64_t{104}, true)) != g_UpmixCompletions.end());
  }
  // A request bound to the previous EMSS track generation must be
  // rejected rather than carried into the reopened track.
  auto staleControl = std::make_shared<OpusDolbyTranscodeControl>();
  g_StaleControlForRollback = staleControl.get();
  staleControl->RequestUpmixEnabled(true, 103, kSessionId, 42);
  AudioTranscodeWorker staleWorker(
    std::make_unique<OpusDolbyTranscodeProcessor>(fixture.configuration, staleControl),
    [](AudioTranscodeOutput&& packet) { return !packet.data.empty(); }, limits);
  assert(staleWorker.Start());
  AudioTranscodeInput reopenedInput;
  reopenedInput.data = fixture.packets[0];
  reopenedInput.ptsUs = 0;
  reopenedInput.sessionId = kSessionId + 1;
  reopenedInput.generation = 43;
  reopenedInput.arrivedAt = AudioTranscodeWorker::Clock::now();
  assert(staleWorker.Submit(std::move(reopenedInput)));
  std::this_thread::sleep_for(100ms);
  staleWorker.Stop();
  staleWorker.WaitForRetirement();
  g_StaleControlForRollback = nullptr;
  g_FirstAttemptControl = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_UpmixCompletionMutex);
    assert(std::find(g_UpmixCompletions.begin(), g_UpmixCompletions.end(),
      std::make_pair(uint64_t{103}, false)) != g_UpmixCompletions.end());
  }
  return 0;
}
