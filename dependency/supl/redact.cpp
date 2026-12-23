#include "supl/redact.hpp"

#include <jer/copy.hpp>
#include <jer/redact.hpp>

#include <external_warnings.hpp>

EXTERNAL_WARNINGS_PUSH
#include <KeyIdentity.h>
#include <KeyIdentity4.h>
#include <MAC.h>
#include <Notification.h>
#include <PosPayLoad.h>
#include <Position.h>
#include <PositionEstimate.h>
#include <ReportedLocation.h>
#include <SETAuthKey.h>
#include <SETId.h>
#include <SPCSETKey.h>
#include <SPCTID.h>
#include <ThirdPartyID.h>
#include <ULP-PDU.h>
#include <ULP-Velocity.h>
#include <Ver.h>
EXTERNAL_WARNINGS_POP

namespace supl {

void UlpPduDeleter::operator()(ULP_PDU* pdu) const {
    jer::free_struct(&asn_DEF_ULP_PDU, pdu);
}

// The first KEY_RULE_COUNT rules hide key material, the rest identities and positions
static jer::RedactRule const RULES[] = {
    {&asn_DEF_SETAuthKey, nullptr},
    {&asn_DEF_SPCSETKey, nullptr},
    {&asn_DEF_MAC, nullptr},
    {&asn_DEF_KeyIdentity, nullptr},
    {&asn_DEF_KeyIdentity4, nullptr},
    {&asn_DEF_Ver, nullptr},
    {&asn_DEF_SPCTID, nullptr},
    {&asn_DEF_SETId, nullptr},
    {&asn_DEF_ThirdPartyID, nullptr},
    {&asn_DEF_Notification, "requestorId"},
    {&asn_DEF_Notification, "clientName"},
    {&asn_DEF_Position, nullptr},
    {&asn_DEF_PositionEstimate, nullptr},
    {&asn_DEF_ULP_Velocity, nullptr},
    {&asn_DEF_ReportedLocation, nullptr},
    {&asn_DEF_PosPayLoad, nullptr},
};
static size_t const KEY_RULE_COUNT = 7;

UlpPduPtr redact_ulp_pdu(ULP_PDU const& pdu, bool hide_identity, bool hide_keys) {
    auto copy = static_cast<ULP_PDU*>(jer::deep_copy(&asn_DEF_ULP_PDU, &pdu));
    if (!copy) return nullptr;

    auto begin = hide_keys ? 0 : KEY_RULE_COUNT;
    auto end   = hide_identity ? sizeof(RULES) / sizeof(RULES[0]) : KEY_RULE_COUNT;
    if (begin < end) jer::redact(&asn_DEF_ULP_PDU, copy, RULES + begin, end - begin);
    return UlpPduPtr{copy};
}

}  // namespace supl
