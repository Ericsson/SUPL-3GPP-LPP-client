#pragma once
#include <core/core.hpp>

#include <string>

struct ULP_PDU;

namespace supl {

// Encode a redacted copy of `pdu` (see `redact_ulp_pdu`, uses `loglet::hide_identity()` and
// `loglet::hide_key_material()`) as JSON.
// Minified unless `pretty` is set. Returns an empty string on failure or when JER support is
// disabled at build time.
NODISCARD std::string encode_ulp_pdu_jer(ULP_PDU const& pdu, bool pretty = false);

}  // namespace supl
