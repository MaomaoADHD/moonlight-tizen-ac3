#include "opus_dolby_transcode_processor.hpp"

#include "opus_dolby_transcoder.hpp"

void AudDecCompleteSurroundUpmixRequest(uint64_t requestToken, bool success);


#include <limits>
#include <utility>

class OpusDolbyTranscodeProcessor::OpusDolbyTranscoderHolder {
public:
  OpusDolbyTranscoder transcoder;
};

OpusDolbyTranscodeProcessor::OpusDolbyTranscodeProcessor(
    Configuration configuration,
    std::shared_ptr<OpusDolbyTranscodeControl> control)
    : m_Configuration(std::move(configuration)),
      m_Control(std::move(control)),
      m_Transcoder(std::make_unique<OpusDolbyTranscoderHolder>()) {}

OpusDolbyTranscodeProcessor::~OpusDolbyTranscodeProcessor() {
  // AudioTranscodeWorker destroys the processor on its processing thread.
  Cleanup();
}

bool OpusDolbyTranscodeProcessor::Initialize() {
  if (m_Transcoder == nullptr || m_Control == nullptr) return false;

  m_Transcoder->transcoder.SetDiagnostics(m_Configuration.diagnostics);
  if (!m_Transcoder->transcoder.Initialize(
        &m_Configuration.opus,
        m_Configuration.outputChannels,
        m_Configuration.useBackSurround,
        m_Configuration.eac3,
        m_Configuration.preSkipSamples)) {
    return false;
  }

  m_OutputFrameSamples = m_Transcoder->transcoder.GetOutputFrameSamples();
  if (m_OutputFrameSamples <= 0) {
    m_Transcoder->transcoder.Cleanup();
    return false;
  }

  // Reinitialization after a track-generation change must preserve the latest
  // requested upmix state, not revert to the construction-time preference.
  const uint64_t initialRequestToken = m_Control->GetRequestToken();
  if (initialRequestToken != 0) {
    // A live request belongs to the track generation captured at request time.
    // Leave it pending until Process() sees an input from that exact generation.
    m_Control->m_UpmixChangePending.store(true, std::memory_order_release);
  } else {
    m_Control->m_UpmixChangePending.exchange(false, std::memory_order_acq_rel);
    m_Transcoder->transcoder.SetUpmixEnabled(
        m_Control->m_UpmixEnabled.load(std::memory_order_acquire));
  }
  m_FirstInputPtsUs = 0;
  m_NextOutputPtsUs = 0;
  m_SourceArrivedAt = {};
  m_HaveSourceArrival = false;
  m_HaveInputPts = false;
  m_HaveOutputPts = false;
  m_Initialized = true;
  return true;
}

bool OpusDolbyTranscodeProcessor::Process(
    const AudioTranscodeInput& input,
    std::vector<AudioTranscodeOutput>& output) {
  output.clear();
  if (!m_Initialized || m_Transcoder == nullptr ||
      input.data.empty() ||
      input.data.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    return false;
  }

  // SetUpmixEnabled touches transcoder-owned staging state. Apply requests only
  // here, on the same thread that owns and processes the FFmpeg contexts.
  bool deferUpmixRequest = false;
  const uint64_t pendingRequestToken = m_Control->GetRequestToken();
  if (pendingRequestToken != 0) {
    const uint64_t requestGeneration = m_Control->GetRequestGeneration();
    const int32_t requestSessionId = m_Control->GetRequestSessionId();
    if (input.generation < requestGeneration) {
      // Older queued packets must not consume a request issued for a newer
      // track generation. Keep the operation pending for its matching input.
      deferUpmixRequest = true;
    } else if (input.generation > requestGeneration ||
               input.sessionId != requestSessionId) {
      // A newer track generation/session superseded this operation.
      AudDecCompleteSurroundUpmixRequest(pendingRequestToken, false);
      m_Control->ClearRequestToken(pendingRequestToken);
    }
  }

  if (!deferUpmixRequest && m_Control->m_UpmixChangePending.exchange(
          false, std::memory_order_acq_rel)) {
    const uint64_t requestedToken = m_Control->GetRequestToken();
    const bool requestedEnabled =
      m_Control->m_UpmixEnabled.load(std::memory_order_acquire);
    if (requestedToken == m_Control->GetRequestToken()) {
      const bool accepted =
        m_Transcoder->transcoder.SetUpmixEnabled(requestedEnabled);
      if (requestedToken == m_Control->GetRequestToken()) {
        m_Control->SetRequestAccepted(accepted);
      } else {
        m_Control->m_UpmixChangePending.store(true, std::memory_order_release);
      }
    } else {
      m_Control->m_UpmixChangePending.store(true, std::memory_order_release);
    }
  }
  const uint64_t upmixRequestToken =
    deferUpmixRequest ? 0 : m_Control->GetRequestToken();
  const bool upmixRequestAccepted =
    !deferUpmixRequest && m_Control->IsRequestAccepted();

  if (!m_HaveSourceArrival) {
    m_SourceArrivedAt = input.arrivedAt;
    m_HaveSourceArrival = true;
  }

  std::vector<std::vector<uint8_t>> encodedPackets;
  bool upmixStateApplied = false;
#if defined(MOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS)
  m_LastUpmixStateApplied = false;
#endif
  if (!m_Transcoder->transcoder.Transcode(
        input.data.data(), static_cast<int>(input.data.size()), encodedPackets,
        0, 0, &upmixStateApplied)) {
    return false;
  }
#if defined(MOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS)
  m_LastUpmixStateApplied = upmixStateApplied;
#endif
  // The request is session-scoped, not packet-scoped. Confirm only after the
  // transcoder reports that decoded samples actually traversed the requested
  // processing path. A timeout or newer request invalidates this token.
  if (upmixRequestAccepted && upmixStateApplied && upmixRequestToken != 0 &&
      m_Control->GetRequestToken() == upmixRequestToken) {
    AudDecCompleteSurroundUpmixRequest(upmixRequestToken, true);
    m_Control->ClearRequestToken(upmixRequestToken);
  }
  // The encoder may buffer PCM across several Opus inputs before emitting its
  // first access unit. Timestamp that output from the first input accepted by
  // FFmpeg, not from the later packet that happened to release the encoder.
  if (!m_HaveInputPts) {
    m_FirstInputPtsUs = input.ptsUs;
    m_HaveInputPts = true;
  }

  const int64_t durationUs =
      (static_cast<int64_t>(m_OutputFrameSamples) * 1000000LL) / 48000LL;
  if (durationUs <= 0) return false;

  if (!m_HaveOutputPts) {
    m_NextOutputPtsUs = m_FirstInputPtsUs;
    m_HaveOutputPts = true;
  }

  output.reserve(encodedPackets.size());
  for (auto& encoded : encodedPackets) {
    if (encoded.empty()) continue;
    AudioTranscodeOutput packet;
    packet.data = std::move(encoded);
    packet.ptsUs = m_NextOutputPtsUs;
    packet.durationUs = durationUs;
    packet.sessionId = input.sessionId;
    packet.generation = input.generation;
    packet.producedAt = AudioTranscodeWorker::Clock::now();
    packet.sourceArrivedAt = m_SourceArrivedAt;
    m_NextOutputPtsUs += durationUs;
    output.push_back(std::move(packet));
  }
  if (!output.empty()) {
    // The encoder has emitted the oldest buffered access unit(s). Any
    // residual samples now begin no earlier than the current input packet.
    m_SourceArrivedAt = input.arrivedAt;
  }
  return true;
}

#if defined(MOONLIGHT_SURROUND_UPMIX_DIAGNOSTICS)
const SurroundUpmixFilter::Diagnostics&
OpusDolbyTranscodeProcessor::GetUpmixFilterDiagnosticsForTest() const {
  static const SurroundUpmixFilter::Diagnostics empty{};
  return m_Transcoder != nullptr
    ? m_Transcoder->transcoder.GetUpmixFilterDiagnosticsForTest() : empty;
}

bool OpusDolbyTranscodeProcessor::IsUpmixEffectivelyEnabledForTest() const {
  return m_Transcoder != nullptr &&
    m_Transcoder->transcoder.IsUpmixEffectivelyEnabledForTest();
}
#endif

void OpusDolbyTranscodeProcessor::Cleanup() {
  if (m_Transcoder != nullptr) {
    // Keep the processor object reusable: the worker reinitializes it on
    // the same owner thread when the EMSS track generation changes.
    m_Transcoder->transcoder.Cleanup();
  }
  m_OutputFrameSamples = 0;
  m_FirstInputPtsUs = 0;
  m_NextOutputPtsUs = 0;
  m_SourceArrivedAt = {};
  m_HaveSourceArrival = false;
  m_HaveInputPts = false;
  m_HaveOutputPts = false;
  m_Initialized = false;
}
