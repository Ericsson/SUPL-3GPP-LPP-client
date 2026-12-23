#pragma once
#include <lpp/message.hpp>

namespace lpp {

// Deep copy of `message` for printing. With `hide_keys` key material (CipheringKeyData-r15) is
// scrubbed. With `hide_identity` location estimates (LocationCoordinates, used by the
// ProvideLocationInformation locationEstimate and the NR location information), velocity estimates
// (Velocity) and the approximate target location in assistance data (GNSS-ReferenceLocation) and
// WLAN AP locations (LocationDataLCI-r14) are also scrubbed. The original `message` is never
// modified. Returns nullptr if the copy fails.
NODISCARD Message redact_message(Message const& message, bool hide_identity, bool hide_keys = true);

}  // namespace lpp
