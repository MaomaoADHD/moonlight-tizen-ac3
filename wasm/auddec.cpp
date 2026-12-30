#include "moonlight_wasm.hpp"
#include "audio_timing_stats.hpp"
#include "audio_transcode_worker.hpp"
#include "audio_emss_track_context.hpp"
#include "opus_dolby_transcode_processor.hpp"
#include "opus_pcm_transcode_processor.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <mutex>
#include <chrono>
#include <string>

#include <emscripten.h>

#include "samsung/wasm/elementary_media_packet.h"
#include "samsung/wasm/operation_result.h"
#include "dolby_decoder.hpp"
#include "../moonlight-common-c/src/SurroundUpmixAvailability.h"

using std::chrono_literals::operator""s;
using std::chrono_literals::operator""ms;
using TimeStamp = samsung::wasm::Seconds;

#define MAX_CHANNEL_COUNT 8
#define FRAME_SIZE 240

static constexpr TimeStamp kAudioBufferMargin = 100ms;

// Number of decoded frames kept in the Web Audio slot pool. Frames are handed to the main
// thread by pointer, so a slot must stay untouched long enough for the scheduler to read it.
// The pool covers well over a second of audio, because a slot that is overwritten before the
// main thread got to it is played as the audio of a later frame rather than being skipped.
static constexpr int kAudioSlotCount = 128;

// Largest number of samples per channel the Web Audio slot pool can hold. The RTSP negotiation
// never asks for more than 10 ms of audio per packet, which is 480 samples at 48 kHz. This is
// also the distance between the channels of a frame, as the samples are stored per channel.
static constexpr size_t kAudioSlotStride = 480;

// Largest decoded frame the Web Audio slot pool can hold, over all of the possible channels
static constexpr size_t kAudioSlotElements = kAudioSlotStride * MAX_CHANNEL_COUNT;

// Jitter buffer target used by the Web Audio backend when the user has not selected one
static constexpr int kDefaultAudioJitterMs = 100;
static constexpr TimeStamp kDolbyFrameDuration = 32ms;


static DolbySoftwareDecoder s_DolbyDecoder;
static std::shared_ptr<AudioTranscodeWorker> s_OpusDolbyWorker;
static std::shared_ptr<AudioTranscodeWorker> s_OpusPcmWorker;
static std::shared_ptr<OpusPcmTranscodeControl> s_OpusPcmControl;
static std::shared_ptr<OpusDolbyTranscodeControl> s_OpusDolbyControl;
static std::vector<int16_t> s_DolbyPcm;
static bool s_OpusPcmDecoderInitialized = false;
static bool s_WebAudioFfmpegDecoderInitialized = false;
static int s_DolbyDecodeErrors = 0;
/* Host-negotiated input channels define per-session UI visibility, even on passthrough. */
static std::atomic<int> s_HostAudioInputChannels{0};
static std::atomic<int> s_FfmpegAudioInputChannels{0};
static std::atomic<int> s_FfmpegAudioOutputChannels{0};
using FfmpegUpmixSetter = bool (*)(bool, uint64_t, int32_t, uint64_t);
static std::atomic<FfmpegUpmixSetter> s_FfmpegUpmixSetter{nullptr};

// Audio backend rendering the stream, latched when the audio stream is initialized so that
// the decoding callbacks cannot observe a backend change made while a stream is running
static AudioBackend s_AudioBackend = AudioBackend::Emss;

static bool SetOpusPcmTranscodeUpmixEnabled(bool enabled, uint64_t requestToken,
    int32_t sessionId, uint64_t generation) {
  auto control = std::atomic_load_explicit(&s_OpusPcmControl, std::memory_order_acquire);
  if (!control) return false;
  control->RequestUpmixEnabled(enabled, requestToken, sessionId, generation);
  return true;
}

static bool SetOpusDolbyTranscoderUpmixEnabled(bool enabled, uint64_t requestToken,
    int32_t sessionId, uint64_t generation) {
  auto control = std::atomic_load_explicit(
    &s_OpusDolbyControl, std::memory_order_acquire);
  if (!control) return false;
  control->RequestUpmixEnabled(enabled, requestToken, sessionId, generation);
  return true;
}

static void NotifySurroundUpmixStatus();

static void PublishFfmpegAudioConversion(
    int inputChannels, int outputChannels, FfmpegUpmixSetter upmixSetter) {
  s_FfmpegAudioInputChannels.store(inputChannels, std::memory_order_relaxed);
  s_FfmpegAudioOutputChannels.store(outputChannels, std::memory_order_relaxed);
  s_FfmpegUpmixSetter.store(upmixSetter, std::memory_order_release);
  NotifySurroundUpmixStatus();
}

static void NotifySurroundUpmixStatus() {
  if (g_Instance == nullptr) return;
  int status = 0;
  if (s_AudioBackend == AudioBackend::Emss &&
      s_HostAudioInputChannels.load(std::memory_order_acquire) >= 6) status |= 1;
  if (AudDecIsSurroundUpmixAvailable()) status |= 2;
  if (g_Instance->IsSurroundUpmixEnabled()) status |= 4;
  PostToJsAsync("SurroundUpmixStatusMsg: " + std::to_string(status));
}

static void ClearFfmpegAudioConversion() {
  s_FfmpegUpmixSetter.store(nullptr, std::memory_order_release);
  s_FfmpegAudioInputChannels.store(0, std::memory_order_relaxed);
  s_FfmpegAudioOutputChannels.store(0, std::memory_order_relaxed);
  NotifySurroundUpmixStatus();
}

#if MOONLIGHT_DEBUG_MODE
static void LogAudioTranscodeDiagnostics(
    const OpusDolbyTranscodeDiagnostics& d) {
  emscripten_log(EM_LOG_CONSOLE,
    "Opus Dolby stages (wall us): decoder-send=%llu/%llu/%llu decoder-receive=%llu/%llu/%llu "
    "format-convert=%llu/%llu/%llu shadow-resampler-init=%llu/%llu/%llu "
    "bypass-staging=%llu/%llu/%llu upmix-processing=%llu/%llu/%llu upmix-fifo-write=%llu/%llu/%llu "
    "encoder-fifo-read=%llu/%llu/%llu encoder-send=%llu/%llu/%llu encoder-receive=%llu/%llu/%llu",
    static_cast<unsigned long long>(d.decoderSend.calls), static_cast<unsigned long long>(d.decoderSend.totalUs), static_cast<unsigned long long>(d.decoderSend.maxUs),
    static_cast<unsigned long long>(d.decoderReceive.calls), static_cast<unsigned long long>(d.decoderReceive.totalUs), static_cast<unsigned long long>(d.decoderReceive.maxUs),
    static_cast<unsigned long long>(d.formatConversion.calls), static_cast<unsigned long long>(d.formatConversion.totalUs), static_cast<unsigned long long>(d.formatConversion.maxUs),
    static_cast<unsigned long long>(d.shadowResamplerInit.calls), static_cast<unsigned long long>(d.shadowResamplerInit.totalUs), static_cast<unsigned long long>(d.shadowResamplerInit.maxUs),
    static_cast<unsigned long long>(d.bypassStaging.calls), static_cast<unsigned long long>(d.bypassStaging.totalUs), static_cast<unsigned long long>(d.bypassStaging.maxUs),
    static_cast<unsigned long long>(d.upmixProcessing.calls), static_cast<unsigned long long>(d.upmixProcessing.totalUs), static_cast<unsigned long long>(d.upmixProcessing.maxUs),
    static_cast<unsigned long long>(d.upmixFifoWrite.calls), static_cast<unsigned long long>(d.upmixFifoWrite.totalUs), static_cast<unsigned long long>(d.upmixFifoWrite.maxUs),
    static_cast<unsigned long long>(d.encoderFifoRead.calls), static_cast<unsigned long long>(d.encoderFifoRead.totalUs), static_cast<unsigned long long>(d.encoderFifoRead.maxUs),
    static_cast<unsigned long long>(d.encoderSend.calls), static_cast<unsigned long long>(d.encoderSend.totalUs), static_cast<unsigned long long>(d.encoderSend.maxUs),
    static_cast<unsigned long long>(d.encoderReceive.calls), static_cast<unsigned long long>(d.encoderReceive.totalUs), static_cast<unsigned long long>(d.encoderReceive.maxUs));
  emscripten_log(EM_LOG_CONSOLE,
    "Opus Dolby flow: input=%llu decoded(frames=%llu samples=%llu) upmix(calls=%llu input-samples=%llu output-samples=%llu failures=%llu) "
    "upmix-fifo(requested=%llu written=%llu write-failures=%llu max-depth=%llu) "
    "encoder(frames=%llu packets=%llu bytes=%llu) upmix-encoder(frames=%llu packets=%llu bytes=%llu)",
    static_cast<unsigned long long>(d.inputPackets),
    static_cast<unsigned long long>(d.decodedFrames),
    static_cast<unsigned long long>(d.decodedSamples),
    static_cast<unsigned long long>(d.upmixProcessCalls),
    static_cast<unsigned long long>(d.upmixInputSamples),
    static_cast<unsigned long long>(d.upmixOutputSamples),
    static_cast<unsigned long long>(d.upmixFailures),
    static_cast<unsigned long long>(d.upmixFifoSamplesRequested),
    static_cast<unsigned long long>(d.upmixFifoSamplesWritten),
    static_cast<unsigned long long>(d.upmixFifoWriteFailures),
    static_cast<unsigned long long>(d.fifoMaxSamples),
    static_cast<unsigned long long>(d.encoderFramesSent),
    static_cast<unsigned long long>(d.encoderPacketsReceived),
    static_cast<unsigned long long>(d.encoderBytesReceived),
    static_cast<unsigned long long>(d.upmixEncoderFramesSent),
    static_cast<unsigned long long>(d.upmixEncoderPacketsReceived),
    static_cast<unsigned long long>(d.upmixEncoderBytesReceived));
}
#endif

static void LogAudioTranscodeWorkerStatistics(
    const char* route, const AudioTranscodeWorker::Statistics& stats) {
  emscripten_log(EM_LOG_CONSOLE,
    "Audio transcode %s: input processed=%llu; output produced=%llu delivered=%llu; "
    "failures(process=%llu delivery=%llu); generation resets=%llu reset failures=%llu; "
    "max FFmpeg=%llu us, EMSS append=%llu us",
    route,
    static_cast<unsigned long long>(stats.inputProcessed),
    static_cast<unsigned long long>(stats.outputProduced),
    static_cast<unsigned long long>(stats.outputDelivered),
    static_cast<unsigned long long>(stats.processingFailures),
    static_cast<unsigned long long>(stats.deliveryFailures),
    static_cast<unsigned long long>(stats.generationResets),
    static_cast<unsigned long long>(stats.generationResetFailures),
    static_cast<unsigned long long>(stats.maxProcessDurationUs),
    static_cast<unsigned long long>(stats.maxDeliveryDurationUs));
}

bool AudDecIsSurroundUpmixAvailable() {
  const FfmpegUpmixSetter setter =
    s_FfmpegUpmixSetter.load(std::memory_order_acquire);
  return s_AudioBackend == AudioBackend::Emss &&
    MoonlightIsSurroundUpmixAvailable(
      setter != nullptr,
      s_FfmpegAudioInputChannels.load(std::memory_order_relaxed),
      s_FfmpegAudioOutputChannels.load(std::memory_order_relaxed));
}

bool AudDecSetSurroundUpmixEnabled(bool enabled, uint64_t requestToken) {
  const FfmpegUpmixSetter setter =
    s_FfmpegUpmixSetter.load(std::memory_order_acquire);
  if (!AudDecIsSurroundUpmixAvailable() || setter == nullptr ||
      g_Instance == nullptr) {
    return false;
  }

  int32_t sessionId = 0;
  uint64_t generation = 0;
  uint32_t diagnosticSessionToken = 0;
  if (!g_Instance->GetAudioTrackIdentity(sessionId, generation, diagnosticSessionToken)) return false;
  return setter(enabled, requestToken, sessionId, generation);
}

static TimeStamp s_frameDuration;
static TimeStamp s_pktPts;
static TimeStamp s_estimatedAudioEnd;

static size_t s_samplesPerFrame;
static size_t s_channelCount;
static int s_sampleRate;

static std::chrono::time_point<std::chrono::steady_clock> s_firstAppend;

static bool s_hasFirstFrame = false;
static bool s_AudioSyncEnabled = false;

// Rotating pool of decoded frames for the Web Audio backend. This is statically allocated
// because the scheduler on the main thread reads a slot asynchronously, so the memory must
// stay valid for the lifetime of the application rather than that of a streaming session.
//
// The samples are stored per channel and already scaled to the -1.0 to 1.0 range that the Web
// Audio API expects, so the main thread only has to copy them into an audio buffer. Converting
// them here keeps that work on the audio thread, which is the one thread that Game Mode does
// not load with the video packets that are submitted to the elementary media pipeline.
static float s_AudioSlots[kAudioSlotCount][kAudioSlotElements];
static int s_AudioSlotIndex = 0;

// Interleaved samples of the frame that is being decoded, before it is split per channel

// Index of the next frame handed to the scheduler, which reports the frames that never made
// it to the main thread as gaps in its statistics
static int s_AudioSequence = 0;

// Frames the Opus decoder rejected since the last time it was reported
static int s_AudioDecodeErrors = 0;

static inline TimeStamp FrameDuration(double samplesPerFrame, double sampleRate) {
  // Calculate the duration of a frame based on the number of samples per frame and the sample rate
  return TimeStamp(samplesPerFrame / sampleRate);
}

namespace {
template <typename Function>
bool RunAudioRetryOperation(Function&& operation) {
#if defined(__cpp_exceptions)
  try {
    operation();
    return true;
  } catch (...) {
    return false;
  }
#else
  operation();
  return true;
#endif
}

constexpr uint64_t kAudioRetryDirectLimitNs = 100000000ull;
constexpr uint64_t kAudioRetryFfmpegLimitNs = 200000000ull;
constexpr unsigned kAudioRetryBudget = 16;

struct PendingEmssAudioPacket {
  std::shared_ptr<void> owner;
  std::shared_ptr<std::shared_ptr<AudioEmssTrackContext>> contextSlot;
  samsung::wasm::ElementaryMediaTrack* track = nullptr;
  samsung::wasm::ElementaryMediaPacket packet{};
  std::vector<unsigned char> payload;
  std::shared_ptr<std::atomic<uint32_t>> outputBytes;
  uint64_t durationNs = 0;
  uint64_t generation = 0;
};

std::mutex s_AudioRetryMutex;
std::deque<PendingEmssAudioPacket> s_AudioRetryQueue;
std::atomic<uint64_t> s_AudioDiagnosticsNotifiedGeneration{0};
PendingEmssAudioPacket s_AudioRetryOverflow;
bool s_AudioRetryOverflowValid = false;
uint64_t s_AudioRetryDurationNs = 0;

static uint64_t AudioRetryDurationLimitNs() {
  return s_FfmpegUpmixSetter.load(std::memory_order_acquire) != nullptr
      ? kAudioRetryFfmpegLimitNs : kAudioRetryDirectLimitNs;
}

static void DropAudioRetryOverflowLocked() {
  s_AudioRetryOverflow = PendingEmssAudioPacket{};
  s_AudioRetryOverflowValid = false;
}

static void PromoteAudioRetryOverflowLocked() {
  if (!s_AudioRetryOverflowValid) return;
  const uint64_t limitNs = AudioRetryDurationLimitNs();
  if (s_AudioRetryOverflow.durationNs > limitNs ||
      s_AudioRetryDurationNs > limitNs - s_AudioRetryOverflow.durationNs) return;
  if (!RunAudioRetryOperation([&] {
        s_AudioRetryQueue.push_back(std::move(s_AudioRetryOverflow));
      })) {
    DropAudioRetryOverflowLocked();
    return;
  }
  s_AudioRetryQueue.back().packet.data =
      s_AudioRetryQueue.back().payload.data();
  s_AudioRetryDurationNs += s_AudioRetryQueue.back().durationNs;
  s_AudioRetryOverflow = PendingEmssAudioPacket{};
  s_AudioRetryOverflowValid = false;
}

static void ClearAudioRetryQueueLocked() {
  s_AudioRetryQueue.clear();
  DropAudioRetryOverflowLocked();
  s_AudioRetryDurationNs = 0;
}

static void NotifyAudioDiagnosticsStarted(int32_t sessionId,
                                          uint32_t diagnosticSessionToken,
                                          uint64_t generation) {
  if (sessionId <= 0 || diagnosticSessionToken == 0 || generation == 0 ||
      s_AudioDiagnosticsNotifiedGeneration.exchange(generation, std::memory_order_acq_rel) == generation)
    return;
  MAIN_THREAD_ASYNC_EM_ASM({
    if (window.MoonlightTvAudioDiagnostics &&
        typeof window.MoonlightTvAudioDiagnostics.audioStarted === 'function') {
      window.MoonlightTvAudioDiagnostics.audioStarted('EMSS', $0, $1);
    }
  }, sessionId, diagnosticSessionToken);
}

struct AudioDiagnosticsNotifyOnExit {
  int32_t sessionId = 0;
  uint32_t diagnosticSessionToken = 0;
  uint64_t generation = 0;
  ~AudioDiagnosticsNotifyOnExit() {
    if (sessionId != 0)
      NotifyAudioDiagnosticsStarted(sessionId, diagnosticSessionToken, generation);
  }
};

static bool AppendAudioPacket(
    samsung::wasm::ElementaryMediaTrack* track,
    const samsung::wasm::ElementaryMediaPacket& packet,
    std::shared_ptr<void> owner = {},
    std::shared_ptr<std::atomic<uint32_t>> outputBytes = {}) {
  if (track == nullptr || packet.data == nullptr || packet.data_size == 0 ||
      g_Instance == nullptr) return false;

  std::shared_ptr<void> currentOwner;
  std::shared_ptr<std::shared_ptr<AudioEmssTrackContext>> contextSlot;
  if (!g_Instance->GetAudioTrackAppendContext(
          track, currentOwner, contextSlot)) return false;
  if (!owner) owner = std::move(currentOwner);
  else if (owner.get() != currentOwner.get()) return false;
  auto context = contextSlot
      ? std::atomic_load_explicit(contextSlot.get(), std::memory_order_acquire)
      : std::shared_ptr<AudioEmssTrackContext>{};
  if (!context) return false;
  auto lease = context->AcquireDelivery();
  if (!lease || lease.SessionId() != packet.session_id ||
      !lease.OwnsResource(owner.get())) return false;

  const double durationSeconds = packet.duration.count();
  if (!std::isfinite(durationSeconds) || durationSeconds <= 0.0) return false;
  const double durationNsValue = durationSeconds * 1000000000.0;
  if (durationNsValue > static_cast<double>(UINT64_MAX)) return false;
  const uint64_t durationNs = static_cast<uint64_t>(durationNsValue);
  if (durationNs == 0) return false;

  // Declare the notifier before the lock so its destructor runs after the
  // retry mutex has been released on every return path.
  AudioDiagnosticsNotifyOnExit audioDiagnosticsNotification;
  std::unique_lock<std::mutex> lock(s_AudioRetryMutex);
  // A queue must never carry packets across track resources or generations.
  if (!s_AudioRetryQueue.empty() || s_AudioRetryOverflowValid) {
    const auto& oldest = !s_AudioRetryQueue.empty()
        ? s_AudioRetryQueue.front() : s_AudioRetryOverflow;
    auto oldestContext = oldest.contextSlot
        ? std::atomic_load_explicit(oldest.contextSlot.get(), std::memory_order_acquire)
        : std::shared_ptr<AudioEmssTrackContext>{};
    if (oldest.owner.get() != owner.get() || oldest.track != track ||
        oldest.packet.session_id != packet.session_id ||
        oldest.generation != lease.Generation() ||
        !oldestContext || oldestContext != context || !oldestContext->IsValid()) {
      ClearAudioRetryQueueLocked();
    }
  }

  PromoteAudioRetryOverflowLocked();

  auto recordAccepted = [](const PendingEmssAudioPacket& entry) {
    if (entry.outputBytes) {
      SaturatingAtomicAdd(*entry.outputBytes,
          static_cast<uint32_t>(entry.packet.data_size));
    }
  };

  auto getAudioSyncTime = [&](const samsung::wasm::ElementaryMediaPacket& value,
                              TimeStamp& ntp) {
    if (!s_hasFirstFrame) {
      s_firstAppend = std::chrono::steady_clock::now();
      s_hasFirstFrame = true;
    }
    ntp = std::chrono::steady_clock::now() - s_firstAppend;
    if (s_AudioSyncEnabled && ntp + kAudioBufferMargin < s_estimatedAudioEnd) {
      MoonlightInstance::ClLogMessage("Dropping audio packet after retry FIFO to avoid audio overflow: "
        "PTS=%.03f NTP=%.03f estimated-end=%.03f\n",
        value.pts.count(), ntp.count(), s_estimatedAudioEnd.count());
      return false;
    }
    return true;
  };
  auto recordSubmitted = [](const samsung::wasm::ElementaryMediaPacket& value,
                            TimeStamp ntp) {
    s_estimatedAudioEnd = std::max(s_estimatedAudioEnd, ntp) + value.duration;
  };
  auto appendResult = [](samsung::wasm::ElementaryMediaTrack* target,
                         const samsung::wasm::ElementaryMediaPacket& value) {
    return target->AppendPacket(value).operation_result;
  };
  auto isRetryable = [](samsung::wasm::OperationResult result) {
    // EMSS buffer-full is BACKPRESSURE; invalid track state is the
    // not-prepared condition. Other errors are permanent and are not retried.
    return result == samsung::wasm::OperationResult::kAppendBufferFull ||
        result == samsung::wasm::OperationResult::kAppendInvalidTrackState;
  };

  unsigned retries = 0;
  while (!s_AudioRetryQueue.empty() && retries < kAudioRetryBudget) {
    auto& pending = s_AudioRetryQueue.front();
    pending.packet.data = pending.payload.data();
    TimeStamp ntp;
    ++retries;
    if (!getAudioSyncTime(pending.packet, ntp)) {
      s_AudioRetryDurationNs -= pending.durationNs;
      s_AudioRetryQueue.pop_front();
      PromoteAudioRetryOverflowLocked();
      continue;
    }
    const auto result = appendResult(pending.track, pending.packet);
    if (result == samsung::wasm::OperationResult::kSuccess) {
      recordSubmitted(pending.packet, ntp);
      recordAccepted(pending);
      if (audioDiagnosticsNotification.sessionId == 0) {
        audioDiagnosticsNotification.sessionId = pending.packet.session_id;
        audioDiagnosticsNotification.diagnosticSessionToken = lease.DiagnosticSessionToken();
        audioDiagnosticsNotification.generation = pending.generation;
      }
      s_AudioRetryDurationNs -= pending.durationNs;
      s_AudioRetryQueue.pop_front();
      PromoteAudioRetryOverflowLocked();
      continue;
    }
    if (isRetryable(result)) {
      // Match WMP: a blocked retry drops the one deferred overflow packet,
      // but retains the bounded FIFO head for the next callback.
      DropAudioRetryOverflowLocked();
      break;
    }
    if (result == samsung::wasm::OperationResult::kAppendIgnored) {
      // Samsung explicitly marks old-session packets as ignored, not errors.
      ClearAudioRetryQueueLocked();
      return true;
    }

    // Permanent append errors discard that packet; newer packets may proceed.
    s_AudioRetryDurationNs -= pending.durationNs;
    s_AudioRetryQueue.pop_front();
    PromoteAudioRetryOverflowLocked();
  }

  // If older packets remain, preserve FIFO order by queueing this newer one.
  // Otherwise try direct delivery before allocating a retry copy.
  if (s_AudioRetryQueue.empty() && !s_AudioRetryOverflowValid &&
      retries < kAudioRetryBudget) {
    TimeStamp ntp;
    if (!getAudioSyncTime(packet, ntp)) return true;
    const auto result = appendResult(track, packet);
    if (result == samsung::wasm::OperationResult::kSuccess) {
      recordSubmitted(packet, ntp);
      if (outputBytes) {
        SaturatingAtomicAdd(*outputBytes, static_cast<uint32_t>(packet.data_size));
      }
      audioDiagnosticsNotification.sessionId = packet.session_id;
      audioDiagnosticsNotification.diagnosticSessionToken = lease.DiagnosticSessionToken();
      audioDiagnosticsNotification.generation = lease.Generation();
      return true;
    }
    if (result == samsung::wasm::OperationResult::kAppendIgnored) {
      ClearAudioRetryQueueLocked();
      return true;
    }
    if (!isRetryable(result)) return false;
  }

  const uint64_t limitNs = AudioRetryDurationLimitNs();
  if (s_AudioRetryOverflowValid || durationNs > limitNs ||
      s_AudioRetryDurationNs > limitNs) return false;

  return RunAudioRetryOperation([&] {
    PendingEmssAudioPacket pending;
    pending.owner = std::move(owner);
    pending.contextSlot = std::move(contextSlot);
    pending.track = track;
    pending.packet = packet;
    pending.payload.assign(static_cast<const unsigned char*>(packet.data),
        static_cast<const unsigned char*>(packet.data) + packet.data_size);
    pending.packet.data = pending.payload.data();
    pending.outputBytes = std::move(outputBytes);
    pending.durationNs = durationNs;
    pending.generation = lease.Generation();

    if (durationNs <= limitNs - s_AudioRetryDurationNs) {
      s_AudioRetryQueue.push_back(std::move(pending));
      s_AudioRetryQueue.back().packet.data =
          s_AudioRetryQueue.back().payload.data();
      s_AudioRetryDurationNs += durationNs;
    } else {
      // WMP keeps one deferred packet outside the bounded FIFO while older
      // packets retire; another newer packet is dropped until it is promoted.
      s_AudioRetryOverflow = std::move(pending);
      s_AudioRetryOverflow.packet.data = s_AudioRetryOverflow.payload.data();
      s_AudioRetryOverflowValid = true;
    }
  });
}

static void ClearAudioRetryQueue() {
  std::lock_guard<std::mutex> lock(s_AudioRetryMutex);
  ClearAudioRetryQueueLocked();
}
} // namespace

static bool s_LoggedFirstOpusPassthroughPacket = false;

static void AppendOpusPassthroughPacket(samsung::wasm::ElementaryMediaTrack* track,
  samsung::wasm::SessionId session_id, const unsigned char* sampleData, int sampleLength) {
  samsung::wasm::ElementaryMediaPacket pkt {
    s_pktPts,
    s_pktPts,
    s_frameDuration,
    true,
    static_cast<size_t>(sampleLength),
    const_cast<unsigned char*>(sampleData),
    0, 0, 0, 1,
    session_id
  };

  if (AppendAudioPacket(track, pkt)) {
    s_pktPts += s_frameDuration;
    if (!s_LoggedFirstOpusPassthroughPacket) {
      MoonlightInstance::ClLogMessage("Opus passthrough: first compressed packet accepted by EMSS\n");
      s_LoggedFirstOpusPassthroughPacket = true;
    }
  } else {
    MoonlightInstance::ClLogMessage("Opus passthrough: EMSS rejected an audio packet\n");
  }
}

static void DecodeAndScheduleFrame(const unsigned char* sampleData, int sampleLength) {
  if (!s_WebAudioFfmpegDecoderInitialized || sampleData == nullptr || sampleLength <= 0) return;

  int decodeLen = 0;
  if (!s_DolbyDecoder.Decode(sampleData, sampleLength, s_DolbyPcm, decodeLen)) {
    if (++s_AudioDecodeErrors % 100 == 1) {
      MoonlightInstance::ClLogMessage("FFmpeg libopus decoder rejected %d Web Audio packets\n",
        s_AudioDecodeErrors);
    }
    return;
  }
  if (decodeLen <= 0) return;
  if (decodeLen > static_cast<int>(kAudioSlotStride) ||
      s_DolbyPcm.size() != static_cast<size_t>(decodeLen) * s_channelCount) {
    MoonlightInstance::ClLogMessage(
      "FFmpeg libopus decoder returned an invalid Web Audio frame (%d samples, %zu PCM values, %zu channels)\n",
      decodeLen, s_DolbyPcm.size(), s_channelCount);
    ++s_AudioDecodeErrors;
    return;
  }

  float* slot = s_AudioSlots[s_AudioSlotIndex];
  for (size_t channel = 0; channel < s_channelCount; channel++) {
    float* output = slot + channel * kAudioSlotStride;
    for (int sample = 0; sample < decodeLen; sample++) {
      output[sample] =
        s_DolbyPcm[static_cast<size_t>(sample) * s_channelCount + channel] / 32768.0f;
    }
  }

  s_AudioSlotIndex = (s_AudioSlotIndex + 1) % kAudioSlotCount;
  int sequence = s_AudioSequence++;
  MAIN_THREAD_ASYNC_EM_ASM({
    if (typeof window['_audReceiveFrame'] === 'function') {
      window['_audReceiveFrame']($0, $1, $2, $3, $4, $5);
    }
  }, (int)(size_t)slot, decodeLen, (int)s_channelCount, s_sampleRate,
     (int)kAudioSlotStride, sequence);
}

int MoonlightInstance::AudDecInit(int audioConfiguration, POPUS_MULTISTREAM_CONFIGURATION opusConfig, void* context, int arFlags) {
  ClearAudioRetryQueue();
  ClLogMessage("MoonlightInstance::AudDecInit\n");

  g_Instance->m_SurroundUpmixEnabled.store(false, std::memory_order_release);
  g_Instance->m_OpusSoftwareDecode.store(false, std::memory_order_release);
  s_HostAudioInputChannels.store(0, std::memory_order_release);
  ClearFfmpegAudioConversion();
  const int hostInputChannels =
    (LiIsAc3AudioNegotiated() || LiIsEac3AudioNegotiated())
      ? CHANNEL_COUNT_FROM_AUDIO_CONFIGURATION(audioConfiguration)
      : (opusConfig != nullptr ? opusConfig->channelCount : 0);
  s_HostAudioInputChannels.store(hostInputChannels, std::memory_order_release);
  s_OpusPcmDecoderInitialized = false;
  s_WebAudioFfmpegDecoderInitialized = false;

  // Latch the audio backend selected for this streaming session
  s_AudioBackend = g_Instance->m_AudioBackend;
  NotifySurroundUpmixStatus();

  // Skip initializing audio decoders when the audio output is disabled, as every audio packet is discarded
  if (s_AudioBackend == AudioBackend::Disabled) {
    ClLogMessage("Audio output is disabled, so the audio stream will be discarded\n");
    g_Instance->m_StatsLayoutAudioReady.store(true, std::memory_order_release);
    g_Instance->TryPublishPerformanceStatsLayout();
    return 0;
  }

  // Initialize packet timestamp and per-session audio bitrate counters.
  s_pktPts = 0s;
  g_Instance->m_AudioBytesReceived.store(0, std::memory_order_relaxed);
  g_Instance->m_AudioBytesOutput->store(0, std::memory_order_relaxed);

  if (g_Instance->m_OpusToDolbyTranscode.load() &&
      s_AudioBackend == AudioBackend::Emss) {
    auto resources = std::atomic_load_explicit(
      &g_Instance->m_AudioTrackResources, std::memory_order_acquire);
    if (opusConfig == nullptr || !resources ||
        !g_Instance->m_AudioTrackContextSlot) {
      ClLogMessage("Cannot start Opus-to-Dolby worker without negotiated Opus config and EMSS track resources\n");
      return -1;
    }
    const int requestedOutputChannels =
      CHANNEL_COUNT_FROM_AUDIO_CONFIGURATION(audioConfiguration);
    // E-AC-3 is limited to 5.1. Keep the Opus decoder's input channel count
    // independent so an unexpected 7.1 stream can still be decoded and downmixed.
    const int outputChannels = kOpusDolbyTranscodeEac3 && requestedOutputChannels == 8
      ? 6 : requestedOutputChannels;
    s_channelCount = static_cast<size_t>(outputChannels);
    s_sampleRate = 48000;
    s_samplesPerFrame = opusConfig->samplesPerFrame;
    s_frameDuration = FrameDuration(opusConfig->samplesPerFrame, opusConfig->sampleRate);

    OpusDolbyTranscodeProcessor::Configuration processorConfig;
    processorConfig.opus = *opusConfig;
    processorConfig.outputChannels = outputChannels;
    processorConfig.useBackSurround = g_Instance->m_DolbyChannelLayout != "Normal";
    processorConfig.eac3 = kOpusDolbyTranscodeEac3;
    processorConfig.initialUpmixEnabled =
      g_Instance->m_SurroundUpmixEnabled.load(std::memory_order_acquire);
#if MOONLIGHT_DEBUG_MODE
    auto transcoderDiagnostics = std::make_shared<OpusDolbyTranscodeDiagnostics>();
    processorConfig.diagnostics = transcoderDiagnostics;
#endif

    auto control = std::make_shared<OpusDolbyTranscodeControl>();
    control->RequestUpmixEnabled(processorConfig.initialUpmixEnabled);
    std::atomic_store_explicit(
      &s_OpusDolbyControl, control, std::memory_order_release);

    auto contextSlot = g_Instance->m_AudioTrackContextSlot;
    auto outputBytes = g_Instance->m_AudioBytesOutput;
    auto worker = std::make_shared<AudioTranscodeWorker>(
      std::make_unique<OpusDolbyTranscodeProcessor>(processorConfig, control),
      [resources, contextSlot, outputBytes](AudioTranscodeOutput&& output) {
        auto context = std::atomic_load_explicit(
          contextSlot.get(), std::memory_order_acquire);
        if (!context) return false;
        auto lease = context->AcquireDelivery();
        if (!lease || lease.Generation() != output.generation ||
            lease.SessionId() != output.sessionId ||
            !lease.OwnsResource(resources.get())) {
          return false;
        }

        const TimeStamp packetPts(
          static_cast<double>(output.ptsUs) / 1000000.0);
        const TimeStamp packetDuration(
          static_cast<double>(output.durationUs) / 1000000.0);
        samsung::wasm::ElementaryMediaPacket dolbyPacket {
          packetPts,
          packetPts,
          packetDuration,
          true,
          output.data.size(),
          output.data.data(),
          0, 0, 0, 1,
          output.sessionId
        };

        const bool appended = AppendAudioPacket(
          &resources->track, dolbyPacket, resources, outputBytes);
        return appended && context->IsValid();
      },
      AudioTranscodeWorker::Completion{},
#if MOONLIGHT_DEBUG_MODE
      [transcoderDiagnostics](const AudioTranscodeWorker::Statistics& stats) {
        LogAudioTranscodeWorkerStatistics("Opus->E-AC-3", stats);
        LogAudioTranscodeDiagnostics(*transcoderDiagnostics);
      });
#else
      [](const AudioTranscodeWorker::Statistics& stats) {
        LogAudioTranscodeWorkerStatistics("Opus->E-AC-3", stats);
      });
#endif

    if (!worker->Start()) {
      std::atomic_store_explicit(
        &s_OpusDolbyControl,
        std::shared_ptr<OpusDolbyTranscodeControl>{},
        std::memory_order_release);
      ClLogMessage("Failed to initialize FFmpeg Opus-to-%s worker (%d channels)\n",
        kOpusDolbyTranscodeEac3 ? "E-AC-3" : "AC-3", outputChannels);
      return -1;
    }
    auto previousWorker = std::atomic_exchange_explicit(
      &s_OpusDolbyWorker, worker, std::memory_order_acq_rel);
    if (previousWorker) previousWorker->Stop();

    s_estimatedAudioEnd = 0s;
    s_hasFirstFrame = false;
    s_AudioSyncEnabled = g_Instance->m_AudioSyncEnabled;
    PublishFfmpegAudioConversion(
      opusConfig->channelCount, outputChannels,
      SetOpusDolbyTranscoderUpmixEnabled);
    const double inputPacketDurationMs =
      1000.0 * opusConfig->samplesPerFrame / opusConfig->sampleRate;
    const double outputFrameDurationMs =
      kDolbyFrameDuration.count() * 1000.0;
    ClLogMessage("Initialized FFmpeg Opus decoder (%d input channels) + %s encoder "
      "(%d output channels, 48 kHz); Opus input: %d samples / %.2f ms, "
      "Dolby output: %d samples / %.2f ms\n",
      opusConfig->channelCount, kOpusDolbyTranscodeEac3 ? "E-AC-3" : "AC-3",
      outputChannels, opusConfig->samplesPerFrame, inputPacketDurationMs,
      1536, outputFrameDurationMs);
    g_Instance->m_StatsLayoutAudioReady.store(true, std::memory_order_release);
    g_Instance->TryPublishPerformanceStatsLayout();
    return 0;
  }

  // Native AC-3/E-AC-3 packets remain compressed until EMSS applies the
  // selected DecodingMode. No FFmpeg Dolby-to-PCM decoder is initialized here.
  if (s_AudioBackend == AudioBackend::Emss &&
      (LiIsAc3AudioNegotiated() || LiIsEac3AudioNegotiated())) {
    s_DolbyPcm.clear();
    s_DolbyDecodeErrors = 0;
    s_channelCount = CHANNEL_COUNT_FROM_AUDIO_CONFIGURATION(audioConfiguration);
    if (!LiIsEac3AudioNegotiated() && s_channelCount == 8) {
      s_channelCount = 6;
    }
    s_sampleRate = 48000;
    s_frameDuration = kDolbyFrameDuration;
    s_estimatedAudioEnd = 0s;
    s_hasFirstFrame = false;
    s_AudioSyncEnabled = g_Instance->m_AudioSyncEnabled;
    ClLogMessage("Initialized native compressed Dolby input (%s, %d channels) for EMSS decoding\n",
      LiIsEac3AudioNegotiated() ? "E-AC-3" : "AC-3",
      static_cast<int>(s_channelCount));
    g_Instance->m_StatsLayoutAudioReady.store(true, std::memory_order_release);
    g_Instance->TryPublishPerformanceStatsLayout();
    return 0;
  }

  // Initialize the Opus packet timing and negotiated input layout.
  s_samplesPerFrame = opusConfig->samplesPerFrame;
  s_channelCount = opusConfig->channelCount;
  s_sampleRate = opusConfig->sampleRate;

  // Calculate the frame duration based on the samples per frame (240) and sample rate (48000)
  s_frameDuration = FrameDuration(opusConfig->samplesPerFrame, opusConfig->sampleRate);

  // Decode the host's Opus channel count unchanged, then resample/remap to
  // the channel layout registered with EMSS.
  s_OpusPcmDecoderInitialized = false;
  if (s_AudioBackend == AudioBackend::WebAudio ||
      (s_AudioBackend == AudioBackend::Emss &&
       (g_Instance->m_AudioPlaybackMode == "EMSS_OPUS_SOFTWARE" ||
        (g_Instance->m_AudioPlaybackMode == "WMP_MOONLIGHT_PCM" &&
         !g_Instance->m_OpticalOutputEnabled)))) {
    const int inputChannels = opusConfig->channelCount;
    const std::string& selectedLayout = g_Instance->m_DolbyChannelLayout;
    // Web Audio preserves the negotiated Opus channel layout; EMSS uses the selected layout.
    DolbyOpusOutputLayout outputLayout = DolbyOpusOutputLayout::Discrete;
    int outputChannels = inputChannels;
    if (s_AudioBackend == AudioBackend::Emss && selectedLayout == "Stereo") {
      outputLayout = DolbyOpusOutputLayout::Stereo;
      outputChannels = 2;
    } else if (s_AudioBackend == AudioBackend::Emss && selectedLayout == "Surround") {
      outputLayout = DolbyOpusOutputLayout::Surround;
      outputChannels = 3;
    } else if (s_AudioBackend == AudioBackend::Emss && selectedLayout == "3_1") {
      outputLayout = DolbyOpusOutputLayout::ThreeOne;
      outputChannels = 4;
    } else if (s_AudioBackend == AudioBackend::Emss && selectedLayout == "Normal") {
      outputLayout = DolbyOpusOutputLayout::FiveOne;
      outputChannels = 6;
    } else if (s_AudioBackend == AudioBackend::Emss && selectedLayout == "Back") {
      outputLayout = DolbyOpusOutputLayout::FiveOneBack;
      outputChannels = 6;
    } else if (s_AudioBackend == AudioBackend::Emss && selectedLayout == "7_1") {
      outputLayout = DolbyOpusOutputLayout::SevenOne;
      outputChannels = 8;
    }

    // EMSS receives PCM in the selected speaker layout. kDiscrete instead
    // preserves the actual 2/6/8-channel layout negotiated with the host.
    s_channelCount = static_cast<size_t>(outputChannels);
    s_sampleRate = 48000;
    s_WebAudioFfmpegDecoderInitialized = s_AudioBackend == AudioBackend::WebAudio;
    if (s_AudioBackend == AudioBackend::Emss) {
      auto resources = std::atomic_load_explicit(&g_Instance->m_AudioTrackResources, std::memory_order_acquire);
      auto contextSlot = g_Instance->m_AudioTrackContextSlot;
      if (!resources || !contextSlot) return -1;
      OpusPcmTranscodeProcessor::Configuration config;
      config.sampleRate = opusConfig->sampleRate;
      config.inputChannels = inputChannels;
      config.outputChannels = outputChannels;
      config.streams = opusConfig->streams;
      config.coupledStreams = opusConfig->coupledStreams;
      for (int channel = 0; channel < 8; ++channel) config.mapping[channel] = opusConfig->mapping[channel];
      config.outputLayout = outputLayout;
      auto control = std::make_shared<OpusPcmTranscodeControl>();
      control->RequestUpmixEnabled(
        g_Instance->m_SurroundUpmixEnabled.load(std::memory_order_acquire));
      std::atomic_store_explicit(&s_OpusPcmControl, control, std::memory_order_release);
      auto outputBytes = g_Instance->m_AudioBytesOutput;
      auto worker = std::make_shared<AudioTranscodeWorker>(
        std::make_unique<OpusPcmTranscodeProcessor>(config, control),
        [resources, contextSlot, outputBytes](AudioTranscodeOutput&& output) {
          auto context = std::atomic_load_explicit(contextSlot.get(), std::memory_order_acquire);
          if (!context) return false;
          auto lease = context->AcquireDelivery();
          if (!lease || lease.Generation() != output.generation ||
              lease.SessionId() != output.sessionId || !lease.OwnsResource(resources.get())) return false;
          const TimeStamp pts(static_cast<double>(output.ptsUs) / 1000000.0);
          const TimeStamp duration(static_cast<double>(output.durationUs) / 1000000.0);
          samsung::wasm::ElementaryMediaPacket packet {
            pts, pts, duration, true, output.data.size(), output.data.data(),
            0, 0, 0, 1, output.sessionId
          };
          const bool appended = AppendAudioPacket(
            &resources->track, packet, resources, outputBytes);
          return appended && context->IsValid();
        },
        AudioTranscodeWorker::Completion{},
        [](const AudioTranscodeWorker::Statistics& stats) {
          LogAudioTranscodeWorkerStatistics("Opus->PCM", stats);
        });
      if (!worker->Start()) return -1;
      auto previous = std::atomic_exchange_explicit(&s_OpusPcmWorker, worker, std::memory_order_acq_rel);
      if (previous) previous->Stop();
      s_OpusPcmDecoderInitialized = true;
      g_Instance->m_OpusSoftwareDecode.store(true, std::memory_order_release);
      PublishFfmpegAudioConversion(inputChannels, outputChannels, SetOpusPcmTranscodeUpmixEnabled);
      ClLogMessage("Initialized worker-owned FFmpeg Opus-to-PCM (%d -> %d channels)\\n", inputChannels, outputChannels);
    } else {
      if (!s_DolbyDecoder.InitializeOpus(opusConfig->sampleRate, inputChannels, outputChannels,
            opusConfig->streams, opusConfig->coupledStreams, opusConfig->mapping, outputLayout)) return -1;
      s_DolbyPcm.clear();
      ClLogMessage("Initialized FFmpeg libopus decoder (%d -> %d channels; backend=WebAudio)\\n",
        inputChannels, outputChannels);
    }
    s_DolbyPcm.clear();
    s_DolbyDecodeErrors = 0;
  }

  // Initialize the estimated audio end time
  s_estimatedAudioEnd = 0s;

  // Flag indicating whether this is the first frame of audio to be decoded
  s_hasFirstFrame = false;
  s_LoggedFirstOpusPassthroughPacket = false;

  // Set the audio synchronization flag based on instance configuration
  s_AudioSyncEnabled = g_Instance->m_AudioSyncEnabled;

  // Prepare the audio scheduler when the Web Audio backend is selected
  if (s_AudioBackend == AudioBackend::WebAudio) {
    // Refuse to stream audio that cannot fit in a slot of the pool, as writing a larger
    // frame would corrupt the neighboring slots that are waiting to be scheduled
    if (s_samplesPerFrame > kAudioSlotStride || s_channelCount > MAX_CHANNEL_COUNT) {
      ClLogMessage("Decoded audio frames of %d samples over %d channels are too large for the Web Audio backend!\n",
        (int)s_samplesPerFrame, (int)s_channelCount);
      return -1;
    }

    // Report the audio format the RTSP negotiation settled on, so that a packet duration other
    // than the expected one can be told apart from the scheduler falling behind
    ClLogMessage("Negotiated %d samples per frame over %d channels at %d Hz, which is %.1f ms of audio per packet\n",
      (int)s_samplesPerFrame, (int)s_channelCount, s_sampleRate, s_frameDuration.count() * 1000.0);

    // Start writing decoded frames at the beginning of the slot pool
    s_AudioSlotIndex = 0;
    s_AudioSequence = 0;
    s_AudioDecodeErrors = 0;

    // Select the jitter buffer target requested by the user, or the default one when unset
    int audioJitterMs = g_Instance->m_AudioJitterMs > 0 ? g_Instance->m_AudioJitterMs : kDefaultAudioJitterMs;
    ClLogMessage("Selected the Web Audio backend with a jitter buffer of %d ms\n", audioJitterMs);

    // Publish the jitter buffer target to the audio scheduler in platform/audio.js
    MAIN_THREAD_ASYNC_EM_ASM({
      window['_mlAudioTargetMs'] = $0;
    }, audioJitterMs);
  } else {
    ClLogMessage("Selected the EMSS audio backend\n");
  }

  g_Instance->m_StatsLayoutAudioReady.store(true, std::memory_order_release);
  g_Instance->TryPublishPerformanceStatsLayout();
  return 0;
}

void MoonlightInstance::AudDecCleanup(void) {
  AudDecCompleteSurroundUpmixRequest(false);
  if (g_Instance != nullptr)
    g_Instance->m_SurroundUpmixEnabled.store(false, std::memory_order_release);
  s_HostAudioInputChannels.store(0, std::memory_order_release);
  auto transcodeWorker = std::atomic_exchange_explicit(
    &s_OpusDolbyWorker, std::shared_ptr<AudioTranscodeWorker>{},
    std::memory_order_acq_rel);
  if (transcodeWorker) transcodeWorker->Stop();
  auto pcmWorker = std::atomic_exchange_explicit(
    &s_OpusPcmWorker, std::shared_ptr<AudioTranscodeWorker>{},
    std::memory_order_acq_rel);
  if (pcmWorker) pcmWorker->Stop();
  // Stop all synchronous FFmpeg submissions before clearing retry packets or
  // changing the session's 100/200ms route-dependent FIFO budget.
  ClearAudioRetryQueue();
  ClearFfmpegAudioConversion();
  std::atomic_store_explicit(&s_OpusPcmControl,
    std::shared_ptr<OpusPcmTranscodeControl>{}, std::memory_order_release);
  std::atomic_store_explicit(
    &s_OpusDolbyControl, std::shared_ptr<OpusDolbyTranscodeControl>{},
    std::memory_order_release);
  if (g_Instance != nullptr) {
    g_Instance->m_OpusToDolbyTranscode.store(false);
  }
  s_DolbyDecoder.Cleanup();
  s_DolbyPcm.clear();
  s_OpusPcmDecoderInitialized = false;
  s_WebAudioFfmpegDecoderInitialized = false;
  if (g_Instance != nullptr)
    g_Instance->m_OpusSoftwareDecode.store(false, std::memory_order_release);
  if (g_Instance != nullptr) {
    g_Instance->m_DolbySoftwareDecode.store(false);
  }

  // Stop the audio scheduler so it does not keep playing frames that were decoded
  // before the streaming session ended
  if (s_AudioBackend == AudioBackend::WebAudio) {
    MAIN_THREAD_ASYNC_EM_ASM({
      if (typeof window['stopAudioScheduler'] === 'function') {
        window['stopAudioScheduler']();
      }
    });
  }

}

void MoonlightInstance::AudDecDecodeAndPlaySample(char* sampleData, int sampleLength) {
  // Count compressed payload bytes for a measured incoming audio bitrate in the stats overlay.
  if (g_Instance != nullptr && sampleLength > 0 &&
      g_Instance->m_PerformanceStatsEnabled.load(std::memory_order_relaxed) &&
      g_Instance->m_PerformanceStatsEnabled.load(std::memory_order_relaxed)) {
    SaturatingAtomicAdd(g_Instance->m_AudioBytesReceived, static_cast<uint32_t>(sampleLength));
  }

  // Discard the audio packet without decoding it when the audio output is disabled
  if (s_AudioBackend == AudioBackend::Disabled) {
    return;
  }

  // Native AC-3/E-AC-3 frames remain compressed and are submitted to EMSS.
  // The selected EMSS DecodingMode controls how the TV processes the track.
  if (LiIsAc3AudioNegotiated() || LiIsEac3AudioNegotiated()) {
    if (s_AudioBackend != AudioBackend::Emss || !g_Instance->m_AudioStarted ||
        !g_Instance->m_AudioSessionIdKnown.load(std::memory_order_acquire)) {
      return;
    }

    const char* codecName = LiIsEac3AudioNegotiated() ? "E-AC-3" : "AC-3";
    const TimeStamp packetPts = s_pktPts;
    s_pktPts += kDolbyFrameDuration;

    if (sampleData == nullptr || sampleLength <= 0) {
      return;
    }

    // Native Dolby packets remain compressed until EMSS applies the selected DecodingMode.
    samsung::wasm::ElementaryMediaPacket compressedPacket {
      packetPts,
      packetPts,
      kDolbyFrameDuration,
      true,
      static_cast<size_t>(sampleLength),
      reinterpret_cast<unsigned char*>(sampleData),
      0, 0, 0, 1,
      g_Instance->m_AudioSessionId.load()
    };
    auto trackResources = std::atomic_load_explicit(
      &g_Instance->m_AudioTrackResources, std::memory_order_acquire);
    if (!trackResources || !AppendAudioPacket(&trackResources->track, compressedPacket)) {
      ClLogMessage("Append %s audio packet failed\n", codecName);
      return;
    }

    return;
  }

  // If native Dolby was not negotiated, keep the Dolby output requirement by
  // decoding incoming Opus and encoding AC-3/E-AC-3 locally with FFmpeg.
  if (g_Instance->m_OpusToDolbyTranscode.load()) {
    if (s_AudioBackend != AudioBackend::Emss || !g_Instance->m_AudioStarted ||
        sampleData == nullptr || sampleLength <= 0) {
      return;
    }

    auto contextSlot = g_Instance->m_AudioTrackContextSlot;
    auto context = contextSlot
      ? std::atomic_load_explicit(contextSlot.get(), std::memory_order_acquire)
      : std::shared_ptr<AudioEmssTrackContext>{};
    if (!context) {
      return;
    }
    auto lease = context->AcquireDelivery();
    if (!lease) {
      return;
    }

    AudioTranscodeInput input;
    input.data.assign(reinterpret_cast<const uint8_t*>(sampleData),
      reinterpret_cast<const uint8_t*>(sampleData) + sampleLength);
    input.ptsUs = std::chrono::duration_cast<std::chrono::microseconds>(
      s_pktPts).count();
    input.sessionId = lease.SessionId();
    input.generation = lease.Generation();
    s_pktPts += s_frameDuration;

    auto worker = std::atomic_load_explicit(
      &s_OpusDolbyWorker, std::memory_order_acquire);
    if (!worker || !worker->Submit(std::move(input))) {
    }
    return;
  }

  // Web Audio uses FFmpeg libopus too, preserving the negotiated channel layout.
  // Its decoded PCM goes to the browser scheduler, not the EMSS elementary track.
  if (s_AudioBackend == AudioBackend::WebAudio) {
    DecodeAndScheduleFrame(reinterpret_cast<unsigned char*>(sampleData), sampleLength);
    return;
  }

  if (s_OpusPcmDecoderInitialized) {
    if (!g_Instance->m_AudioStarted || !g_Instance->m_AudioSessionIdKnown.load(std::memory_order_acquire) ||
        sampleData == nullptr || sampleLength <= 0) {
      return;
    }
    auto slot = g_Instance->m_AudioTrackContextSlot;
    auto context = slot ? std::atomic_load_explicit(slot.get(), std::memory_order_acquire)
                        : std::shared_ptr<AudioEmssTrackContext>{};
    if (!context) {
      return;
    }
    auto lease = context->AcquireDelivery();
    if (!lease) {
      return;
    }
    AudioTranscodeInput input;
    input.data.assign(reinterpret_cast<const uint8_t*>(sampleData),
      reinterpret_cast<const uint8_t*>(sampleData) + sampleLength);
    input.ptsUs = std::chrono::duration_cast<std::chrono::microseconds>(s_pktPts).count();
    input.sessionId = lease.SessionId();
    input.generation = lease.Generation();
    s_pktPts += s_frameDuration;
    auto worker = std::atomic_load_explicit(&s_OpusPcmWorker, std::memory_order_acquire);
    if (!worker || !worker->Submit(std::move(input)))
    return;
  }

  // Check if audio playback has not started
  if (!g_Instance->m_AudioStarted ||
      !g_Instance->m_AudioSessionIdKnown.load(std::memory_order_acquire)) {
    return;
  }

  // Submit compressed Opus directly when EMSS accepted the experimental Opus track.
  if (g_Instance->m_OpusPassthrough.load()) {
    auto trackResources = std::atomic_load_explicit(
      &g_Instance->m_AudioTrackResources, std::memory_order_acquire);
    if (!trackResources) return;
    AppendOpusPassthroughPacket(&trackResources->track,
      g_Instance->m_AudioSessionId.load(),
      reinterpret_cast<unsigned char*>(sampleData), sampleLength);
  } else {
    // Every supported EMSS Opus mode is selected during track registration.
    // Reaching this branch means the session has no valid decoder route.
    ClLogMessage("Unexpected Opus packet without a selected decoder route\n");
    return;
  }

}

// NOTE: The capabilities are updated before every connection in ConnectionThreadFunc, as the
// Web Audio backend also announces CAPABILITY_SUPPORTS_ARBITRARY_AUDIO_DURATION. The value
// below is the one used by the EMSS backend, which is the default audio backend.
AUDIO_RENDERER_CALLBACKS MoonlightInstance::s_ArCallbacks = {
  .init = MoonlightInstance::AudDecInit,
  .cleanup = MoonlightInstance::AudDecCleanup,
  .decodeAndPlaySample = MoonlightInstance::AudDecDecodeAndPlaySample,
  .capabilities = CAPABILITY_DIRECT_SUBMIT,
};
