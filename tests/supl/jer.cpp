#include <doctest/doctest.h>
#include <json_check.hpp>

#include <jer/copy.hpp>
#include <jer/encode.hpp>
#include <loglet/loglet.hpp>
#include <lpp/messages/provide_location_information.hpp>
#include <lpp/session.hpp>
#include <supl/jer.hpp>
#include <supl/redact.hpp>
#include <time/gps.hpp>
#include <time/tai.hpp>

#include "encode.hpp"

#include <external_warnings.hpp>

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

EXTERNAL_WARNINGS_PUSH
#include <OCTET_STRING.h>
#include <PosPayLoad.h>
#include <Position.h>
#include <PositionEstimate.h>
#include <SETAuthKey.h>
#include <SETId.h>
#include <SLPAddress.h>
#include <SUPLPOS.h>
#include <SessionID.h>
#include <SetSessionID.h>
#include <SlpSessionID.h>
#include <StatusCode.h>
#include <ULP-PDU.h>
#include <ULP-Velocity.h>
#include <UTCTime.h>
#include <UlpMessage.h>
#include <Ver2-PosPayLoad-extension.h>
#include <uper_decoder.h>
#include <uper_encoder.h>
EXTERNAL_WARNINGS_POP

namespace {

uint64_t const IMSI = 240011234567890ull;

struct HideIdentityScope {
    bool previous;
    explicit HideIdentityScope(bool hide) : previous(loglet::hide_identity()) {
        loglet::set_hide_identity(hide);
    }
    ~HideIdentityScope() { loglet::set_hide_identity(previous); }
};

std::string hex(uint8_t const* data, size_t size) {
    static char const HEX[] = "0123456789ABCDEF";
    std::string       result;
    for (size_t i = 0; i < size; i++) {
        result.push_back(HEX[data[i] >> 4]);
        result.push_back(HEX[data[i] & 0xF]);
    }
    return result;
}

std::string hex(OCTET_STRING_t const& octet) {
    return hex(octet.buf, octet.size);
}

std::vector<uint8_t> uper(ULP_PDU const& pdu) {
    void*                buffer = nullptr;
    auto                 size = uper_encode_to_new_buffer(&asn_DEF_ULP_PDU, nullptr, &pdu, &buffer);
    std::vector<uint8_t> result;
    if (size > 0) {
        auto bytes = static_cast<uint8_t*>(buffer);
        result.assign(bytes, bytes + size);
    }
    free(buffer);
    return result;
}

supl::UlpPduPtr decode(supl::EncodedMessage const& message) {
    ULP_PDU* pdu = nullptr;
    auto result  = uper_decode_complete(nullptr, &asn_DEF_ULP_PDU, reinterpret_cast<void**>(&pdu),
                                        message.data(), message.size());
    if (result.code != RC_OK) {
        ASN_STRUCT_FREE(asn_DEF_ULP_PDU, pdu);
        return nullptr;
    }
    return supl::UlpPduPtr{pdu};
}

supl::Session::SET set_session() {
    supl::Session::SET set{};
    set.is_active = true;
    set.id        = 1024;
    set.identity  = supl::Identity::imsi(IMSI);
    return set;
}

supl::Session::SLP slp_session() {
    supl::Session::SLP slp{};
    slp.is_active = true;
    slp.id[0]     = 0xDE;
    slp.id[1]     = 0xAD;
    slp.id[2]     = 0xBE;
    slp.id[3]     = 0xEF;
    uint8_t ipv4[4]{10, 0, 0, 1};
    slp.identity = supl::Identity::ipv4(ipv4);
    return slp;
}

supl::SETCapabilities set_capabilities() {
    supl::SETCapabilities capabilities{};
    capabilities.pos_technology.agps_set_assisted = true;
    capabilities.pos_technology.agps_set_based    = true;
    capabilities.pref_method                      = supl::PrefMethod::NoPreference;
    capabilities.pos_protocol.lpp                 = {true, 18, 4, 0};
    return capabilities;
}

std::vector<uint8_t> lpp_payload() {
    lpp::LocationInformation location{};
    location.time     = ts::Tai{ts::Gps::from_week_tow(2400, 345600.0)};
    location.location = lpp::LocationShape::ha_ellipsoid_with_uncertainty(
        57.70887, 11.97456, lpp::HorizontalAccuracy::from_1sigma(0.5, 0.3, 45.0));

    lpp::messages::ProvideLocationInformation data{};
    data.location_information = location;
    auto message              = lpp::messages::create_provide_location_information(data);
    return lpp::Session::encode_lpp_message(message);
}

// Encode a message with supl::encode and keep a copy of the PDU passed to the observer
template <typename T>
supl::UlpPduPtr encode_message(T const& message, supl::EncodedMessage* encoded) {
    auto            set = set_session();
    auto            slp = slp_session();
    supl::UlpPduPtr captured;
    *encoded = supl::encode(supl::VERSION_2_1, set, slp, message, [&](ULP_PDU const& pdu) {
        captured.reset(static_cast<ULP_PDU*>(jer::deep_copy(&asn_DEF_ULP_PDU, &pdu)));
    });
    return captured;
}

supl::START start_message(supl::Cell cell) {
    supl::START start{};
    start.set_capabilities = set_capabilities();
    start.application_id   = {"test", "ericsson", "1.0"};
    start.location_id      = {cell};
    return start;
}

ULP_PDU* create_pdu(UlpMessage_PR present) {
    auto pdu             = static_cast<ULP_PDU*>(calloc(1, sizeof(ULP_PDU)));
    pdu->version.maj     = 2;
    pdu->version.min     = 1;
    pdu->message.present = present;

    auto set           = static_cast<SetSessionID*>(calloc(1, sizeof(SetSessionID)));
    set->sessionId     = 1024;
    set->setId.present = SETId_PR_imsi;
    uint8_t imsi[8]{0x42, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0xF0};
    OCTET_STRING_fromBuf(&set->setId.choice.imsi, reinterpret_cast<char const*>(imsi), 8);
    pdu->sessionID.setSessionID = set;

    auto    slp = static_cast<SlpSessionID*>(calloc(1, sizeof(SlpSessionID)));
    uint8_t id[4]{0xDE, 0xAD, 0xBE, 0xEF};
    OCTET_STRING_fromBuf(&slp->sessionID, reinterpret_cast<char const*>(id), 4);
    slp->slpId.present                  = SLPAddress_PR_iPAddress;
    slp->slpId.choice.iPAddress.present = IPAddress_PR_ipv4Address;
    uint8_t ipv4[4]{10, 0, 0, 1};
    OCTET_STRING_fromBuf(&slp->slpId.choice.iPAddress.choice.ipv4Address,
                         reinterpret_cast<char const*>(ipv4), 4);
    pdu->sessionID.slpSessionID = slp;
    return pdu;
}

void set_bits(BIT_STRING_t& bits, size_t count, uint8_t pattern) {
    bits.size        = (count + 7) / 8;
    bits.bits_unused = static_cast<int>(bits.size * 8 - count);
    bits.buf         = static_cast<uint8_t*>(malloc(bits.size));
    memset(bits.buf, pattern, bits.size);
    bits.buf[bits.size - 1] = static_cast<uint8_t>(bits.buf[bits.size - 1] << bits.bits_unused);
}

long const LATITUDE  = 6721234;
long const LONGITUDE = 1112345;

supl::UlpPduPtr create_end() {
    auto  pdu = create_pdu(UlpMessage_PR_msSUPLEND);
    auto& end = pdu->message.choice.msSUPLEND;

    end.statusCode  = static_cast<StatusCode_t*>(calloc(1, sizeof(StatusCode_t)));
    *end.statusCode = StatusCode_posMethodFailure;

    end.position = static_cast<Position*>(calloc(1, sizeof(Position)));
    OCTET_STRING_fromString(&end.position->timestamp, "251209142000Z");
    end.position->positionEstimate.latitudeSign = PositionEstimate__latitudeSign_south;
    end.position->positionEstimate.latitude     = LATITUDE;
    end.position->positionEstimate.longitude    = LONGITUDE;

    end.position->velocity          = static_cast<ULP_Velocity*>(calloc(1, sizeof(ULP_Velocity)));
    end.position->velocity->present = ULP_Velocity_PR_horvel;
    set_bits(end.position->velocity->choice.horvel.bearing, 9, 0x5A);
    set_bits(end.position->velocity->choice.horvel.horspeed, 16, 0x5A);
    return supl::UlpPduPtr{pdu};
}

supl::UlpPduPtr create_response() {
    auto  pdu      = create_pdu(UlpMessage_PR_msSUPLRESPONSE);
    auto& response = pdu->message.choice.msSUPLRESPONSE;

    response.posMethod           = PosMethod_ver2_agnssSETbased;
    response.sETAuthKey          = static_cast<SETAuthKey*>(calloc(1, sizeof(SETAuthKey)));
    response.sETAuthKey->present = SETAuthKey_PR_shortKey;
    set_bits(response.sETAuthKey->choice.shortKey, 128, 0xAB);
    response.keyIdentity4 = static_cast<KeyIdentity4_t*>(calloc(1, sizeof(KeyIdentity4_t)));
    set_bits(*response.keyIdentity4, 128, 0xCD);
    return supl::UlpPduPtr{pdu};
}

std::string to_jer(ULP_PDU const& pdu, bool hide, bool pretty = false) {
    HideIdentityScope scope{hide};
    return supl::encode_ulp_pdu_jer(pdu, pretty);
}

void check_valid_jer(ULP_PDU const& pdu) {
    if (!jer::supported()) {
        CHECK(supl::encode_ulp_pdu_jer(pdu).empty());
        return;
    }

    for (auto hide : {false, true}) {
        for (auto pretty : {false, true}) {
            CAPTURE(hide);
            CAPTURE(pretty);
            auto   json   = to_jer(pdu, hide, pretty);
            size_t offset = 0;
            REQUIRE(!json.empty());
            CHECK_MESSAGE(test_utils::is_valid_json(json, &offset), "invalid JSON at offset ",
                          offset, ": ", json.substr(offset > 40 ? offset - 40 : 0, 80));
            CHECK(json.find("unsupported") == std::string::npos);
            if (!pretty) CHECK(json.find('\n') == std::string::npos);
        }
    }
}

std::string imsi_hex(ULP_PDU const& pdu) {
    REQUIRE(pdu.sessionID.setSessionID);
    REQUIRE(pdu.sessionID.setSessionID->setId.present == SETId_PR_imsi);
    return hex(pdu.sessionID.setSessionID->setId.choice.imsi);
}

void check_identity(ULP_PDU const& pdu) {
    auto imsi = imsi_hex(pdu);
    REQUIRE(imsi != "0000000000000000");

    auto visible = supl::redact_ulp_pdu(pdu, false);
    REQUIRE(visible);
    CHECK(imsi_hex(*visible) == imsi);

    auto hidden = supl::redact_ulp_pdu(pdu, true);
    REQUIRE(hidden);
    CHECK(imsi_hex(*hidden) == "0000000000000000");
    CHECK(imsi_hex(pdu) == imsi);

    if (jer::supported()) {
        CHECK(test_utils::json_scalar(to_jer(pdu, false), "imsi") == "\"" + imsi + "\"");
        CHECK(test_utils::json_scalar(to_jer(pdu, true), "imsi") == "\"0000000000000000\"");
        CHECK(to_jer(pdu, true).find(imsi) == std::string::npos);
    }
}

}  // namespace

TEST_SUITE("SuplJer") {
    TEST_CASE("START with LTE and NR cell") {
        for (auto cell : {supl::Cell::lte(240, 1, 1234, 0x1234567, 42),
                          supl::Cell::nr(240, 1, 1234, 0x123456789ull, 42)}) {
            CAPTURE(static_cast<int>(cell.type));
            supl::EncodedMessage encoded;
            auto                 pdu = encode_message(start_message(cell), &encoded);
            REQUIRE(pdu);
            REQUIRE(encoded.size() > 0);
            REQUIRE(pdu->message.present == UlpMessage_PR_msSUPLSTART);
            check_valid_jer(*pdu);
            check_identity(*pdu);

            auto decoded = decode(encoded);
            REQUIRE(decoded);
            if (jer::supported()) {
                auto json = to_jer(*decoded, false);
                CHECK(json == to_jer(*pdu, false));
                CHECK(
                    json.find(cell.type == supl::Cell::Type::LTE ? "\"lteCell\"" : "\"nrCell\"") !=
                    std::string::npos);
                CHECK(json.find("\"msSUPLSTART\"") != std::string::npos);
            }
        }
    }

    TEST_CASE("POS INIT") {
        supl::POSINIT posinit{};
        posinit.set_capabilities = set_capabilities();
        posinit.location_id      = {supl::Cell::lte(240, 1, 1234, 0x1234567)};
        posinit.payloads.push_back({supl::Payload::Type::LPP, lpp_payload()});

        supl::EncodedMessage encoded;
        auto                 pdu = encode_message(posinit, &encoded);
        REQUIRE(pdu);
        REQUIRE(pdu->message.present == UlpMessage_PR_msSUPLPOSINIT);
        check_valid_jer(*pdu);
        check_identity(*pdu);
        if (jer::supported()) {
            CHECK(to_jer(*pdu, false).find("\"msSUPLPOSINIT\"") != std::string::npos);
        }
    }

    TEST_CASE("POS with LPP payload") {
        auto payload = lpp_payload();
        REQUIRE(!payload.empty());

        supl::POS pos{};
        pos.payloads.push_back({supl::Payload::Type::LPP, payload});

        supl::EncodedMessage encoded;
        auto                 pdu = encode_message(pos, &encoded);
        REQUIRE(pdu);
        REQUIRE(pdu->message.present == UlpMessage_PR_msSUPLPOS);
        check_valid_jer(*pdu);
        check_identity(*pdu);

        auto before = uper(*pdu);
        auto hidden = supl::redact_ulp_pdu(*pdu, true);
        REQUIRE(hidden);
        auto& ext = hidden->message.choice.msSUPLPOS.posPayLoad.choice.ver2_PosPayLoad_extension;
        REQUIRE(ext.lPPPayload);
        REQUIRE(ext.lPPPayload->list.count == 1);
        CHECK(ext.lPPPayload->list.array[0]->size == payload.size());
        CHECK(hex(*ext.lPPPayload->list.array[0]) == std::string(payload.size() * 2, '0'));
        CHECK(uper(*pdu) == before);

        if (jer::supported()) {
            auto payload_hex = hex(payload.data(), payload.size());
            CHECK(to_jer(*pdu, false).find(payload_hex) != std::string::npos);
            CHECK(to_jer(*pdu, true).find(payload_hex) == std::string::npos);
        }
    }

    TEST_CASE("END with StatusCode and position") {
        auto pdu = create_end();
        REQUIRE(!uper(*pdu).empty());
        check_valid_jer(*pdu);
        check_identity(*pdu);

        auto before = uper(*pdu);
        auto hidden = supl::redact_ulp_pdu(*pdu, true);
        REQUIRE(hidden);
        auto& estimate = hidden->message.choice.msSUPLEND.position->positionEstimate;
        CHECK(estimate.latitude == 0);
        CHECK(estimate.longitude == 0);
        CHECK(estimate.latitudeSign == PositionEstimate__latitudeSign_north);
        CHECK(*hidden->message.choice.msSUPLEND.statusCode == StatusCode_posMethodFailure);
        CHECK(!uper(*hidden).empty());
        CHECK(uper(*pdu) == before);
        CHECK(pdu->message.choice.msSUPLEND.position->positionEstimate.latitude == LATITUDE);

        if (jer::supported()) {
            auto visible = to_jer(*pdu, false);
            CHECK(test_utils::json_scalar(visible, "statusCode") == "\"posMethodFailure\"");
            CHECK(test_utils::json_scalar(visible, "latitude") == std::to_string(LATITUDE));
            CHECK(test_utils::json_scalar(visible, "longitude") == std::to_string(LONGITUDE));
            CHECK(test_utils::json_scalar(visible, "timestamp") == "\"251209142000Z\"");
            CHECK(test_utils::json_scalar(visible, "bearing") == "\"5A00\"");

            auto json = to_jer(*pdu, true);
            CHECK(test_utils::json_scalar(json, "statusCode") == "\"posMethodFailure\"");
            CHECK(test_utils::json_scalar(json, "latitudeSign") == "\"north\"");
            CHECK(test_utils::json_scalar(json, "latitude") == "0");
            CHECK(test_utils::json_scalar(json, "longitude") == "0");
            CHECK(test_utils::json_scalar(json, "timestamp") == "\"700101000000Z\"");
            CHECK(test_utils::json_scalar(json, "bearing") == "\"0000\"");
            CHECK(test_utils::json_scalar(json, "horspeed") == "\"0000\"");
        }
    }

    TEST_CASE("RESPONSE with SETAuthKey") {
        auto pdu = create_response();
        REQUIRE(!uper(*pdu).empty());
        check_valid_jer(*pdu);

        auto key_bytes =
            hex(pdu->message.choice.msSUPLRESPONSE.sETAuthKey->choice.shortKey.buf, 16);
        REQUIRE(key_bytes == "ABABABABABABABABABABABABABABABAB");

        auto before = uper(*pdu);
        for (auto hide : {false, true}) {
            CAPTURE(hide);
            auto copy = supl::redact_ulp_pdu(*pdu, hide);
            REQUIRE(copy);
            auto& response = copy->message.choice.msSUPLRESPONSE;
            REQUIRE(response.sETAuthKey);
            CHECK(response.sETAuthKey->present == SETAuthKey_PR_shortKey);
            CHECK(response.sETAuthKey->choice.shortKey.size == 16);
            CHECK(hex(response.sETAuthKey->choice.shortKey.buf, 16) == std::string(32, '0'));
            REQUIRE(response.keyIdentity4);
            CHECK(hex(response.keyIdentity4->buf, 16) == std::string(32, '0'));
            CHECK(response.posMethod == PosMethod_ver2_agnssSETbased);

            if (jer::supported()) {
                auto json = to_jer(*pdu, hide);
                CHECK(json.find("ABABABAB") == std::string::npos);
                CHECK(json.find("CDCDCDCD") == std::string::npos);
                CHECK(json.find("\"shortKey\":\"" + std::string(32, '0') + "\"") !=
                      std::string::npos);
                CHECK(test_utils::json_scalar(json, "posMethod") == "\"ver2-agnssSETbased\"");
            }
        }
        CHECK(uper(*pdu) == before);
        CHECK(hex(pdu->message.choice.msSUPLRESPONSE.sETAuthKey->choice.shortKey.buf, 16) ==
              key_bytes);
    }

    TEST_CASE("key material is kept when not hiding keys") {
        auto pdu    = create_response();
        auto before = uper(*pdu);
        auto imsi   = imsi_hex(*pdu);

        for (auto hide : {false, true}) {
            CAPTURE(hide);
            auto copy = supl::redact_ulp_pdu(*pdu, hide, false);
            REQUIRE(copy);
            auto& response = copy->message.choice.msSUPLRESPONSE;
            CHECK(hex(response.sETAuthKey->choice.shortKey.buf, 16) ==
                  "ABABABABABABABABABABABABABABABAB");
            CHECK(hex(response.keyIdentity4->buf, 16) == "CDCDCDCDCDCDCDCDCDCDCDCDCDCDCDCD");
            CHECK(imsi_hex(*copy) == (hide ? "0000000000000000" : imsi));
        }

        if (jer::supported()) {
            struct KeyScope {
                KeyScope() { loglet::set_hide_key_material(false); }
                ~KeyScope() { loglet::set_hide_key_material(true); }
            } scope;
            for (auto hide : {false, true}) {
                CAPTURE(hide);
                auto json = to_jer(*pdu, hide);
                CHECK(json.find("\"shortKey\":\"ABABABABABABABABABABABABABABABAB\"") !=
                      std::string::npos);
                CHECK(json.find("CDCDCDCDCDCDCDCDCDCDCDCDCDCDCDCD") != std::string::npos);
                CHECK((json.find(imsi) == std::string::npos) == hide);
            }
        }
        CHECK(uper(*pdu) == before);
    }
}
