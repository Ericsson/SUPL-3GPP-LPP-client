#pragma once
#include <core/core.hpp>

#include <string>

struct asn_TYPE_descriptor_s;

namespace jer {

// True when the asn1c JER encoder was compiled in (ASN1_JER_SUPPORT=ON)
NODISCARD bool supported() NOEXCEPT;

// Encode `ptr` as JSON (X.697 JER as implemented by asn1c). Returns an empty string on failure or
// when JER support is disabled. Bytes that would make the output invalid UTF-8 (asn1c copies
// IA5String/VisibleString bytes verbatim) are replaced with \u00XX escapes.
NODISCARD std::string encode(asn_TYPE_descriptor_s const* td, void const* ptr, bool pretty);

}  // namespace jer
