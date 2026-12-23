#include "lpp/redact.hpp"

#include <jer/copy.hpp>
#include <jer/redact.hpp>

#include <external_warnings.hpp>

EXTERNAL_WARNINGS_PUSH
#include <CipheringKeyData-r15.h>
#include <GNSS-ReferenceLocation.h>
#include <LPP-Message.h>
#include <LocationCoordinates.h>
#include <LocationDataLCI-r14.h>
#include <Velocity.h>
EXTERNAL_WARNINGS_POP

namespace lpp {

// The first KEY_RULE_COUNT rules hide key material, the rest identities and positions
static jer::RedactRule const RULES[] = {
    {&asn_DEF_CipheringKeyData_r15, nullptr},
    {&asn_DEF_LocationCoordinates, nullptr},
    {&asn_DEF_Velocity, nullptr},
    {&asn_DEF_GNSS_ReferenceLocation, nullptr},
    {&asn_DEF_LocationDataLCI_r14, nullptr},
};
static size_t const KEY_RULE_COUNT = 1;

Message redact_message(Message const& message, bool hide_identity, bool hide_keys) {
    if (!message) return nullptr;

    auto copy = static_cast<LPP_Message*>(jer::deep_copy(&asn_DEF_LPP_Message, message.get()));
    if (!copy) return nullptr;

    auto begin = hide_keys ? 0 : KEY_RULE_COUNT;
    auto end   = hide_identity ? sizeof(RULES) / sizeof(RULES[0]) : KEY_RULE_COUNT;
    if (begin < end) jer::redact(&asn_DEF_LPP_Message, copy, RULES + begin, end - begin);
    return Message{copy};
}

}  // namespace lpp
