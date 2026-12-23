#pragma once
#include <core/core.hpp>

#include <memory>

struct ULP_PDU;

namespace supl {

struct UlpPduDeleter {
    void operator()(ULP_PDU* pdu) const;
};
using UlpPduPtr = std::unique_ptr<ULP_PDU, UlpPduDeleter>;

// Deep copy of `pdu` for printing. With `hide_keys` key and authentication material (SETAuthKey,
// SPCSETKey, MAC, KeyIdentity, KeyIdentity4, Ver, SPCTID) is scrubbed. With `hide_identity` the SET
// identity, third party identities, Notification requestor/client names, positions, velocities,
// reported WLAN/WiMAX locations and positioning payloads (LPP/RRLP/TIA-801 carry location
// estimates) are also scrubbed. The original
// `pdu` is never modified. Returns nullptr if the copy fails.
NODISCARD UlpPduPtr redact_ulp_pdu(ULP_PDU const& pdu, bool hide_identity, bool hide_keys = true);

}  // namespace supl
