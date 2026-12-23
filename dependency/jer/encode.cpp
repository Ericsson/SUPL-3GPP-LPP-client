#include "jer/encode.hpp"

#include <utility>

#include <external_warnings.hpp>

EXTERNAL_WARNINGS_PUSH
#include <asn_application.h>
#ifndef ASN_DISABLE_JER_SUPPORT
#include <jer_encoder.h>
#endif
EXTERNAL_WARNINGS_POP

namespace jer {

bool supported() NOEXCEPT {
#ifndef ASN_DISABLE_JER_SUPPORT
    return true;
#else
    return false;
#endif
}

#ifndef ASN_DISABLE_JER_SUPPORT
static int append_to_string(void const* buffer, size_t size, void* app_key) {
    auto string = static_cast<std::string*>(app_key);
    string->append(static_cast<char const*>(buffer), size);
    return 0;
}

static size_t utf8_sequence_length(std::string const& text, size_t i) {
    auto lead   = static_cast<unsigned char>(text[i]);
    auto length = 0u;
    if (lead >= 0xC2 && lead <= 0xDF) {
        length = 2;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
        length = 3;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
        length = 4;
    } else {
        return 0;
    }
    if (i + length > text.size()) return 0;
    for (auto j = 1u; j < length; j++) {
        auto ch = static_cast<unsigned char>(text[i + j]);
        if (ch < 0x80 || ch > 0xBF) return 0;
    }
    return length;
}

// asn1c copies the bytes of character strings verbatim, so an IA5String/VisibleString containing
// bytes >= 0x80 produces invalid UTF-8. Such bytes can only appear inside JSON strings (member
// names are ASCII), replace each one that is not part of a valid UTF-8 sequence with \u00XX.
static std::string fix_utf8(std::string text) {
    size_t i = 0;
    while (i < text.size() && static_cast<unsigned char>(text[i]) < 0x80)
        i++;
    if (i == text.size()) return text;

    static char const HEX[] = "0123456789ABCDEF";
    std::string       result(text, 0, i);
    while (i < text.size()) {
        auto ch = static_cast<unsigned char>(text[i]);
        if (ch < 0x80) {
            result.push_back(static_cast<char>(ch));
            i++;
            continue;
        }

        auto length = utf8_sequence_length(text, i);
        if (length > 0) {
            result.append(text, i, length);
            i += length;
        } else {
            result += "\\u00";
            result.push_back(HEX[ch >> 4]);
            result.push_back(HEX[ch & 0xF]);
            i++;
        }
    }
    return result;
}
#endif

std::string encode(asn_TYPE_descriptor_s const* td, void const* ptr, bool pretty) {
#ifndef ASN_DISABLE_JER_SUPPORT
    if (!td || !ptr) return {};

    auto flags = pretty ? JER_F : static_cast<jer_encoder_flags_e>(JER_F | JER_F_MINIFIED);

    std::string result;
    auto        rval = jer_encode(td, ptr, flags, append_to_string, &result);
    if (rval.encoded < 0) return {};
    return fix_utf8(std::move(result));
#else
    (void)td;
    (void)ptr;
    (void)pretty;
    return {};
#endif
}

}  // namespace jer
