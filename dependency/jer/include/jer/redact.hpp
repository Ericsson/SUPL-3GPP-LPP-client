#pragma once
#include <core/core.hpp>

#include <stddef.h>

struct asn_TYPE_descriptor_s;

namespace jer {

// A rule matches every value of `type` (member == nullptr) or only the member named `member` of a
// SEQUENCE/SET/CHOICE of `type`.
struct RedactRule {
    asn_TYPE_descriptor_s const* type;
    char const*                  member;
};

// Walk the whole structure and scrub every value matched by a rule. Scrubbing keeps the structure
// (presence, CHOICE alternatives, list lengths, string sizes) and replaces leaf values: integers
// with 0 (or the closest bound if 0 is outside the constraint), enumerations with their first
// value, OCTET/BIT STRINGs with zero bytes, character strings with '0' and UTCTime/GeneralizedTime
// with 1970-01-01 00:00:00 (same layout). The result is still valid and encodable.
void redact(asn_TYPE_descriptor_s const* td, void* ptr, RedactRule const* rules, size_t count);

// Scrub every leaf value of `ptr`.
void scrub(asn_TYPE_descriptor_s const* td, void* ptr);

}  // namespace jer
