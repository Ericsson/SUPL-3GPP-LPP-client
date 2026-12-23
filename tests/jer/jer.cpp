#include <doctest/doctest.h>
#include <json_check.hpp>

#include <jer/copy.hpp>
#include <jer/encode.hpp>
#include <jer/redact.hpp>

#include <external_warnings.hpp>

#include <cstdlib>
#include <cstring>
#include <string>

EXTERNAL_WARNINGS_PUSH
#include <BIT_STRING.h>
#include <ENUMERATED.h>
#include <IA5String.h>
#include <INTEGER.h>
#include <NativeEnumerated.h>
#include <Notification.h>
#include <OCTET_STRING.h>
#include <SPCSETKeylifetime.h>
#include <ThirdParty.h>
#include <ThirdPartyID.h>
#include <UTCTime.h>
#include <UTF8String.h>
#include <asn_SEQUENCE_OF.h>
#ifndef ASN_DISABLE_JER_SUPPORT
#include <jer_encoder.h>
#endif
EXTERNAL_WARNINGS_POP

namespace {

Notification* create_notification() {
    auto notification              = static_cast<Notification*>(calloc(1, sizeof(Notification)));
    notification->notificationType = NotificationType_notificationOnly;
    notification->requestorId      = OCTET_STRING_new_fromBuf(&asn_DEF_OCTET_STRING, "alice", 5);
    notification->clientName       = OCTET_STRING_new_fromBuf(&asn_DEF_OCTET_STRING, "bob", 3);
    return notification;
}

ThirdPartyID* third_party_msisdn(char const* digits) {
    auto id     = static_cast<ThirdPartyID*>(calloc(1, sizeof(ThirdPartyID)));
    id->present = ThirdPartyID_PR_msisdn;
    OCTET_STRING_fromBuf(&id->choice.msisdn, digits, 8);
    return id;
}

#ifndef ASN_DISABLE_JER_SUPPORT
int append(void const* buffer, size_t size, void* key) {
    static_cast<std::string*>(key)->append(static_cast<char const*>(buffer), size);
    return 0;
}

// Raw asn1c JER output without our post-processing. Returns false if the encoder failed.
bool raw_jer(asn_TYPE_descriptor_t const* td, void const* ptr, std::string* out) {
    out->clear();
    auto rval =
        jer_encode(td, ptr, static_cast<jer_encoder_flags_e>(JER_F | JER_F_MINIFIED), append, out);
    return rval.encoded >= 0;
}
#endif

}  // namespace

TEST_SUITE("JerCopy") {
    TEST_CASE("deep copy is independent of the original") {
        auto original = create_notification();
        auto copy     = static_cast<Notification*>(jer::deep_copy(&asn_DEF_Notification, original));
        REQUIRE(copy);
        REQUIRE(copy != original);
        REQUIRE(copy->requestorId);
        CHECK(copy->requestorId != original->requestorId);
        CHECK(copy->requestorId->buf != original->requestorId->buf);
        CHECK(memcmp(copy->requestorId->buf, "alice", 5) == 0);

        copy->requestorId->buf[0] = 'X';
        CHECK(original->requestorId->buf[0] == 'a');

        jer::free_struct(&asn_DEF_Notification, copy);
        jer::free_struct(&asn_DEF_Notification, original);
    }

    TEST_CASE("null input") {
        CHECK(jer::deep_copy(&asn_DEF_Notification, nullptr) == nullptr);
        CHECK(jer::deep_copy(nullptr, nullptr) == nullptr);
        jer::free_struct(&asn_DEF_Notification, nullptr);
    }
}

TEST_SUITE("JerRedact") {
    TEST_CASE("member rule only scrubs the named member") {
        auto                  notification = create_notification();
        jer::RedactRule const rules[]      = {{&asn_DEF_Notification, "requestorId"}};
        jer::redact(&asn_DEF_Notification, notification, rules, 1);

        REQUIRE(notification->requestorId);
        CHECK(notification->requestorId->size == 5);
        CHECK(memcmp(notification->requestorId->buf, "\0\0\0\0\0", 5) == 0);
        CHECK(memcmp(notification->clientName->buf, "bob", 3) == 0);
        CHECK(notification->notificationType == NotificationType_notificationOnly);
        jer::free_struct(&asn_DEF_Notification, notification);
    }

    TEST_CASE("type rule scrubs every element of a list") {
        auto list = static_cast<ThirdParty*>(calloc(1, sizeof(ThirdParty)));
        ASN_SEQUENCE_ADD(&list->list, third_party_msisdn("\x46\x70\x12\x34\x56\x78\x90\xF1"));
        ASN_SEQUENCE_ADD(&list->list, third_party_msisdn("\x46\x70\x98\x76\x54\x32\x10\xF1"));

        jer::RedactRule const rules[] = {{&asn_DEF_ThirdPartyID, nullptr}};
        jer::redact(&asn_DEF_ThirdParty, list, rules, 1);

        REQUIRE(list->list.count == 2);
        for (int i = 0; i < 2; i++) {
            auto& id = *list->list.array[i];
            CHECK(id.present == ThirdPartyID_PR_msisdn);
            CHECK(id.choice.msisdn.size == 8);
            CHECK(memcmp(id.choice.msisdn.buf, "\0\0\0\0\0\0\0\0", 8) == 0);
        }
        jer::free_struct(&asn_DEF_ThirdParty, list);
    }

    TEST_CASE("scrubbed integers stay inside their constraint") {
        SPCSETKeylifetime_t lifetime = 17;
        jer::scrub(&asn_DEF_SPCSETKeylifetime, &lifetime);
        CHECK(lifetime == 1);
    }

    TEST_CASE("scrubbed UTCTime stays a valid time") {
        UTCTime_t time{};
        OCTET_STRING_fromString(&time, "251209142012Z");
        jer::scrub(&asn_DEF_UTCTime, &time);
        CHECK(std::string(reinterpret_cast<char*>(time.buf), time.size) == "700101000000Z");
        if (jer::supported())
            CHECK(jer::encode(&asn_DEF_UTCTime, &time, false) == "\"700101000000Z\"");
        ASN_STRUCT_FREE_CONTENTS_ONLY(asn_DEF_UTCTime, &time);
    }
}

#ifndef ASN_DISABLE_JER_SUPPORT
// Reproducers for defects in the asn1c JER encoder (external/asn.1/skeleton). They assert the
// current (defective) asn1c behaviour, so a failure here means asn1c changed and the workaround or
// documentation can be revisited.
TEST_SUITE("Asn1cJerDefects") {
    TEST_CASE("BIT STRING without buffer fails to encode (worked around by the deep copy)") {
        BIT_STRING_t bits{};
        std::string  raw;
        CHECK(!raw_jer(&asn_DEF_BIT_STRING, &bits, &raw));

        auto copy = jer::deep_copy(&asn_DEF_BIT_STRING, &bits);
        REQUIRE(copy);
        CHECK(jer::encode(&asn_DEF_BIT_STRING, copy, false) == "\"\"");
        jer::free_struct(&asn_DEF_BIT_STRING, copy);
    }

    TEST_CASE("BIT STRING length is not encoded") {
        uint8_t      five_bits[1]{0xB0};
        uint8_t      eight_bits[1]{0xB0};
        BIT_STRING_t a{five_bits, 1, 3, {}};
        BIT_STRING_t b{eight_bits, 1, 0, {}};
        std::string  raw_a, raw_b;
        REQUIRE(raw_jer(&asn_DEF_BIT_STRING, &a, &raw_a));
        REQUIRE(raw_jer(&asn_DEF_BIT_STRING, &b, &raw_b));
        CHECK(raw_a == "\"B0\"");
        CHECK(raw_a == raw_b);
    }

    TEST_CASE("INTEGER larger than 64 bits produces invalid JSON") {
        uint8_t     value[9]{0x01, 0, 0, 0, 0, 0, 0, 0, 0};
        INTEGER_t   integer{value, 9};
        std::string raw;
        REQUIRE(raw_jer(&asn_DEF_INTEGER, &integer, &raw));
        CHECK(raw == "01:00:00:00:00:00:00:00:00");
        CHECK(!test_utils::is_valid_json(raw));
    }

    TEST_CASE("ENUMERATED (INTEGER based) produces XER syntax") {
        static asn_INTEGER_enum_map_t const  MAP[]   = {{0, 3, "red"}, {1, 4, "blue"}};
        static unsigned int const            ORDER[] = {1, 0};
        static asn_INTEGER_specifics_t const SPECS   = {MAP, ORDER, 2, 0, 1, 0, 0};
        auto                                 td      = asn_DEF_ENUMERATED;
        td.specifics                                 = &SPECS;

        uint8_t     value[1]{1};
        INTEGER_t   enumerated{value, 1};
        std::string raw;
        REQUIRE(raw_jer(&td, &enumerated, &raw));
        CHECK(raw == "<blue/>");
        CHECK(!test_utils::is_valid_json(raw));
    }

    TEST_CASE("SEQUENCE OF with a null element produces invalid JSON") {
        auto list = static_cast<ThirdParty*>(calloc(1, sizeof(ThirdParty)));
        ASN_SEQUENCE_ADD(&list->list, third_party_msisdn("\x46\x70\x12\x34\x56\x78\x90\xF1"));
        ASN_SEQUENCE_ADD(&list->list, third_party_msisdn("\x46\x70\x98\x76\x54\x32\x10\xF1"));
        auto last           = list->list.array[1];
        list->list.array[1] = nullptr;

        std::string raw;
        REQUIRE(raw_jer(&asn_DEF_ThirdParty, list, &raw));
        CHECK(raw == "[{\"msisdn\":\"4670123456789"
                     "0F1\"},]");
        CHECK(!test_utils::is_valid_json(raw));

        list->list.array[1] = last;
        jer::free_struct(&asn_DEF_ThirdParty, list);
    }

    TEST_CASE("IA5String bytes are copied verbatim (worked around by jer::encode)") {
        IA5String_t string{};
        OCTET_STRING_fromBuf(&string,
                             "a\xFF"
                             "b",
                             3);
        std::string raw;
        REQUIRE(raw_jer(&asn_DEF_IA5String, &string, &raw));
        CHECK(raw == "\"a\xFF"
                     "b\"");

        auto json = jer::encode(&asn_DEF_IA5String, &string, false);
        CHECK(json == "\"a\\u00FFb\"");
        CHECK(test_utils::is_valid_json(json));
        ASN_STRUCT_FREE_CONTENTS_ONLY(asn_DEF_IA5String, &string);

        UTF8String_t utf8{};
        OCTET_STRING_fromString(&utf8, "caf\xC3\xA9");
        CHECK(jer::encode(&asn_DEF_UTF8String, &utf8, false) == "\"caf\xC3\xA9\"");
        ASN_STRUCT_FREE_CONTENTS_ONLY(asn_DEF_UTF8String, &utf8);
    }

    TEST_CASE("invalid UTCTime fails the whole encoding") {
        UTCTime_t time{};
        OCTET_STRING_fromString(&time, "000000000000Z");
        std::string raw;
        CHECK(!raw_jer(&asn_DEF_UTCTime, &time, &raw));
        ASN_STRUCT_FREE_CONTENTS_ONLY(asn_DEF_UTCTime, &time);
    }
}
#endif
