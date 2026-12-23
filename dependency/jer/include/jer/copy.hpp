#pragma once
#include <core/core.hpp>

struct asn_TYPE_descriptor_s;

namespace jer {

// Deep copy of an asn1c structure. Uses asn_copy() and falls back to a UPER encode/decode round
// trip if the copy fails. Returns nullptr on failure; free with `free_struct()`.
NODISCARD void* deep_copy(asn_TYPE_descriptor_s const* td, void const* ptr);
void            free_struct(asn_TYPE_descriptor_s const* td, void* ptr);

}  // namespace jer
