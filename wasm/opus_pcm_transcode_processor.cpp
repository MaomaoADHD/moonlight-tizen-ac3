#include "opus_pcm_transcode_processor.hpp"

void AudDecCompleteSurroundUpmixRequest(uint64_t requestToken, bool success);


#include <cstring>
#include <limits>
#include <utility>

OpusPcmTranscodeProcessor::OpusPcmTranscodeProcessor(
    Configuration configuration,
    std::shared_ptr<OpusPcmTranscodeControl> control)
    : m_Configuration(std::move(configuration)),
      m_Control(std::move(control)),
      m_Decoder(std::make_unique<DolbySoftwareDecoder>()) {}

OpusPcmTranscodeProcessor::~OpusPcmTranscodeProcessor() {
  Cleanup();
}

bool OpusPcmTranscodeProcessor::Initialize() {
  if (!m_Decoder || !m_Control) return false;
  if (!m_Decoder->InitializeOpus(
        m_Configuration.sampleRate,
        m_Configuration.inputChannels,
        m_Configuration.outputChannels,
        m_Configuration.streams,
        m_Configuration.coupledStreams,
        m_Configuration.mapping,
        m_Configuration.outputLayout)) {
    return false;
  }
  // Cleanup resets decoder controls. Reapply the latest requested value after
  // every generation reinitialization; a concurrent later request remains pending.
  m_Control->m_UpmixChangePending.exchange(false, std::memory_order_acq_rel);
  const uint64_t initialRequestToken = m_Control->GetRequestToken();
  const bool initialRequestAccepted = m_Decoder->SetUpmixEnabled(
      m_Control->m_UpmixEnabled.load(std::memory_order_acquire));
  if (initialRequestToken != 0 &&
      initialRequestToken == m_Control->GetRequestToken()) {
    m_Control->SetRequestAccepted(initialRequestAccepted);
  }
  m_NextOutputPtsUs = 0;
  m_SourceArrivedAt = {};
  m_HaveSourceArrival = false;
  m_HaveOutputPts = false;
  m_Initialized = true;
  return true;
}

bool OpusPcmTranscodeProcessor::Process(
    const AudioTranscodeInput& input,
    std::vector<AudioTranscodeOutput>& output) {
  output.clear();
  if (!m_Initialized || !m_Decoder || input.data.empty() ||
      input.data.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    return false;
  }

  if (m_Control->m_UpmixChangePending.exchange(
        false, std::memory_order_acq_rel)) {
    const uint64_t requestedToken = m_Control->GetRequestToken();
    const bool requestedEnabled =
      m_Control->m_UpmixEnabled.load(std::memory_order_acquire);
    if (requestedToken == m_Control->GetRequestToken()) {
      const bool accepted = m_Decoder->SetUpmixEnabled(requestedEnabled);
      if (requestedToken == m_Control->GetRequestToken()) {
        m_Control->SetRequestAccepted(accepted);
      } else {
        m_Control->m_UpmixChangePending.store(true, std::memory_order_release);
      }
    } else {
      m_Control->m_UpmixChangePending.store(true, std::memory_order_release);
    }
  }
  const uint64_t upmixRequestToken = m_Control->GetRequestToken();
  const bool upmixRequestAccepted = m_Control->IsRequestAccepted();

  if (!m_HaveSourceArrival) {
    m_SourceArrivedAt = input.arrivedAt;
    m_HaveSourceArrival = true;
  }
  if (!m_HaveOutputPts) {
    m_NextOutputPtsUs = input.ptsUs;
    m_HaveOutputPts = true;
  }
  bool upmixApplied = false;
  if (!m_Decoder->Decode(input.data.data(),
        static_cast<int>(input.data.size()), m_Pcm, m_SampleCount,
        0, 0, &upmixApplied)) {
    return false;
  }
  if (upmixRequestAccepted && upmixApplied && upmixRequestToken != 0 &&
      m_Control->GetRequestToken() == upmixRequestToken) {
    AudDecCompleteSurroundUpmixRequest(upmixRequestToken, true);
    m_Control->ClearRequestToken(upmixRequestToken);
  }
  if (m_SampleCount <= 0 || m_Pcm.empty()) return true;

  AudioTranscodeOutput packet;
  packet.data.resize(m_Pcm.size() * sizeof(int16_t));
  std::memcpy(packet.data.data(), m_Pcm.data(), packet.data.size());
  packet.ptsUs = m_NextOutputPtsUs;
  packet.durationUs =
      (static_cast<int64_t>(m_SampleCount) * 1000000LL) / 48000LL;
  if (packet.durationUs <= 0) return false;
  packet.sessionId = input.sessionId;
  packet.generation = input.generation;
  packet.producedAt = AudioTranscodeWorker::Clock::now();
  packet.sourceArrivedAt = m_SourceArrivedAt;
  // Opus->PCM emits the decoded samples for this packet directly. Once
  // emitted, the next packet starts a new source-age span.
  m_HaveSourceArrival = false;
  m_SourceArrivedAt = {};
  m_NextOutputPtsUs += packet.durationUs;
  output.push_back(std::move(packet));
  return true;
}

void OpusPcmTranscodeProcessor::Cleanup() {
  if (m_Decoder) {
    // Keep the decoder object reusable across track-generation resets.
    m_Decoder->Cleanup();
  }
  m_Pcm.clear();
  m_SampleCount = 0;
  m_NextOutputPtsUs = 0;
  m_SourceArrivedAt = {};
  m_HaveSourceArrival = false;
  m_HaveOutputPts = false;
  m_Initialized = false;
}
