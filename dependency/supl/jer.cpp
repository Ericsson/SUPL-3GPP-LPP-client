#include "supl/jer.hpp"
#include "supl/redact.hpp"

#include <jer/encode.hpp>
#include <loglet/loglet.hpp>

#include <external_warnings.hpp>

EXTERNAL_WARNINGS_PUSH
#include <ULP-PDU.h>
EXTERNAL_WARNINGS_POP

namespace supl {

std::string encode_ulp_pdu_jer(ULP_PDU const& pdu, bool pretty) {
    if (!jer::supported()) return {};
    auto copy = redact_ulp_pdu(pdu, loglet::hide_identity(), loglet::hide_key_material());
    if (!copy) return {};
    return jer::encode(&asn_DEF_ULP_PDU, copy.get(), pretty);
}

}  // namespace supl
