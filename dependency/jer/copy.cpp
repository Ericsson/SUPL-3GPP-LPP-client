#include "jer/copy.hpp"

#include <external_warnings.hpp>

#include <stdlib.h>

EXTERNAL_WARNINGS_PUSH
#include <asn_application.h>
#ifndef ASN_DISABLE_UPER_SUPPORT
#include <uper_decoder.h>
#include <uper_encoder.h>
#endif
EXTERNAL_WARNINGS_POP

namespace jer {

#ifndef ASN_DISABLE_UPER_SUPPORT
static void* uper_round_trip(asn_TYPE_descriptor_t const* td, void const* ptr) {
    void* buffer = nullptr;
    auto  size   = uper_encode_to_new_buffer(td, nullptr, ptr, &buffer);
    if (size < 0 || !buffer) {
        free(buffer);
        return nullptr;
    }

    void* copy   = nullptr;
    auto  result = uper_decode_complete(nullptr, td, &copy, buffer, static_cast<size_t>(size));
    free(buffer);
    if (result.code != RC_OK) {
        free_struct(td, copy);
        return nullptr;
    }
    return copy;
}
#endif

void* deep_copy(asn_TYPE_descriptor_s const* td, void const* ptr) {
    if (!td || !ptr) return nullptr;

    void* copy = nullptr;
    if (asn_copy(td, &copy, ptr) == 0 && copy) return copy;
    free_struct(td, copy);

#ifndef ASN_DISABLE_UPER_SUPPORT
    return uper_round_trip(td, ptr);
#else
    return nullptr;
#endif
}

void free_struct(asn_TYPE_descriptor_s const* td, void* ptr) {
    if (!td || !ptr) return;
    ASN_STRUCT_FREE(*td, ptr);
}

}  // namespace jer
