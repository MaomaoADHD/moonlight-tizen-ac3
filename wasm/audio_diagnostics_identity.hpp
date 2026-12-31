#pragma once

#include <cstdint>

// Identity captured with an EMSS packet when it enters the retry queue. The
// token and generation must always travel together with that exact packet.
struct AudioDiagnosticsIdentity {
  uint32_t sessionToken = 0;
  uint64_t generation = 0;
};
