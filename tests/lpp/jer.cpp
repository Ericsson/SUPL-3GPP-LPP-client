#include <doctest/doctest.h>
#include <json_check.hpp>
#include <test_utils.hpp>

#include <loglet/loglet.hpp>
#include <lpp/messages/provide_location_information.hpp>
#include <lpp/messages/request_assistance_data.hpp>
#include <lpp/redact.hpp>
#include <lpp/session.hpp>
#include <time/gps.hpp>
#include <time/tai.hpp>

#include <external_warnings.hpp>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

EXTERNAL_WARNINGS_PUSH
#include <CommonIEsProvideLocationInformation.h>
#include <LPP-Message.h>
#include <LPP-MessageBody.h>
#include <LocationCoordinates.h>
#include <ProvideLocationInformation-r9-IEs.h>
#include <ProvideLocationInformation.h>
#include <Velocity.h>
EXTERNAL_WARNINGS_POP

namespace {

struct HideIdentityScope {
    bool previous;
    explicit HideIdentityScope(bool hide) : previous(loglet::hide_identity()) {
        loglet::set_hide_identity(hide);
    }
    ~HideIdentityScope() { loglet::set_hide_identity(previous); }
};

lpp::Message create_request_assistance_data() {
    lpp::messages::RequestAssistanceData request{};
    request.cell             = supl::Cell::lte(240, 1, 1, 3);
    request.periodic_session = lpp::PeriodicSessionHandle{1, lpp::Initiator::TargetDevice};
    request.gps              = true;
    request.galileo          = true;
    request.delivery_amount  = 32;
    request.ssr_clock        = 1;
    request.ssr_orbit        = 1;
    request.rtk_observations = 1;
    return lpp::messages::create_request_assistance_data(request);
}

double const LATITUDE  = 57.70887;
double const LONGITUDE = 11.97456;

lpp::Message create_provide_location_information() {
    lpp::LocationInformation location{};
    location.time     = ts::Tai{ts::Gps::from_week_tow(2400, 345600.0)};
    location.location = lpp::LocationShape::ha_ellipsoid_altitude_with_uncertainty(
        LATITUDE, LONGITUDE, 42.0, lpp::HorizontalAccuracy::from_1sigma(0.5, 0.3, 45.0),
        lpp::VerticalAccuracy::from_1sigma(0.8));
    location.velocity =
        lpp::VelocityShape::horizontal_vertical(1.5, 90.0, 0.2, lpp::VerticalDirection::Up);

    lpp::HaGnssMetrics metrics{};
    metrics.fix_quality          = lpp::FixQuality::RtkFix;
    metrics.number_of_satellites = 17;
    metrics.age_of_corrections   = 1.2;
    metrics.hdop                 = 0.8;
    metrics.pdop                 = 1.4;

    lpp::messages::ProvideLocationInformation data{};
    data.location_information = location;
    data.gnss_metrics         = metrics;
    return lpp::messages::create_provide_location_information(data);
}

lpp::Message load_lpp_uper(std::string const& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) return nullptr;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
    return lpp::Session::decode_lpp_message(data.data(), data.size());
}

lpp::Message load_provide_assistance_data() {
    return load_lpp_uper(TEST_DATA_DIR "/rtcm/captured/default-20251204_153304.uper");
}

LocationCoordinates const* location_estimate(lpp::Message const& message) {
    auto& pli = message->lpp_MessageBody->choice.c1.choice.provideLocationInformation;
    auto& ies = pli.criticalExtensions.choice.c1.choice.provideLocationInformation_r9;
    if (!ies.commonIEsProvideLocationInformation) return nullptr;
    return ies.commonIEsProvideLocationInformation->locationEstimate;
}

HighAccuracyEllipsoidPointWithAltitudeAndUncertaintyEllipsoid_r15_t const*
ha_location(lpp::Message const& message) {
    auto estimate = location_estimate(message);
    if (!estimate) return nullptr;
    if (estimate->present !=
        LocationCoordinates_PR_highAccuracyEllipsoidPointWithAltitudeAndUncertaintyEllipsoid_v1510)
        return nullptr;
    return &estimate->choice.highAccuracyEllipsoidPointWithAltitudeAndUncertaintyEllipsoid_v1510;
}

void check_valid_jer(lpp::Message const& message) {
    if (!lpp::Session::jer_supported()) {
        CHECK(lpp::Session::encode_lpp_message_jer(message).empty());
        return;
    }

    for (auto pretty : {false, true}) {
        CAPTURE(pretty);
        auto   json   = lpp::Session::encode_lpp_message_jer(message, pretty);
        size_t offset = 0;
        REQUIRE(!json.empty());
        CHECK_MESSAGE(test_utils::is_valid_json(json, &offset), "invalid JSON at offset ", offset,
                      ": ", json.substr(offset > 40 ? offset - 40 : 0, 80));
        if (!pretty) CHECK(json.find('\n') == std::string::npos);
        CHECK(json.front() == '{');
        CHECK(json.find("\"lpp-MessageBody\"") != std::string::npos);
    }
}

}  // namespace

TEST_SUITE("LppJer") {
    TEST_CASE("RequestAssistanceData") {
        auto message = create_request_assistance_data();
        REQUIRE(message);
        check_valid_jer(message);
    }

    TEST_CASE("ProvideAssistanceData from test data") {
        auto files = test_utils::find_files_with_suffix(TEST_DATA_DIR "/rtcm/captured", ".uper");
        REQUIRE(!files.empty());
        for (auto const& file : files) {
            CAPTURE(file);
            auto message = load_lpp_uper(file);
            REQUIRE(message);
            REQUIRE(lpp::is_provide_assistance_data(message));
            check_valid_jer(message);
        }
    }

    TEST_CASE("ProvideLocationInformation with HA-GNSS metrics") {
        auto message = create_provide_location_information();
        REQUIRE(message);
        check_valid_jer(message);

        if (lpp::Session::jer_supported()) {
            auto json = lpp::Session::encode_lpp_message_jer(message);
            CHECK(json.find("\"ha-GNSS-Metrics-r17\"") != std::string::npos);
            CHECK(json.find("\"nrOfUsedSatellites-r17\":17") != std::string::npos);
        }
    }
}

TEST_SUITE("LppRedact") {
    TEST_CASE("location estimate is kept without hide_identity") {
        auto message = create_provide_location_information();
        REQUIRE(message);
        auto original = ha_location(message);
        REQUIRE(original);
        REQUIRE(original->degreesLatitude_r15 != 0);

        auto copy = lpp::redact_message(message, false);
        REQUIRE(copy);
        CHECK(copy.get() != message.get());
        auto redacted = ha_location(copy);
        REQUIRE(redacted);
        CHECK(redacted->degreesLatitude_r15 == original->degreesLatitude_r15);
        CHECK(redacted->degreesLongitude_r15 == original->degreesLongitude_r15);

        if (lpp::Session::jer_supported()) {
            HideIdentityScope scope{false};
            auto              json = lpp::Session::encode_lpp_message_jer(message);
            CHECK(test_utils::json_scalar(json, "degreesLatitude-r15") ==
                  std::to_string(original->degreesLatitude_r15));
        }
    }

    TEST_CASE("location estimate is scrubbed with hide_identity") {
        auto message = create_provide_location_information();
        REQUIRE(message);
        auto before = lpp::Session::encode_lpp_message(message);
        REQUIRE(!before.empty());
        auto original = ha_location(message);
        REQUIRE(original);
        auto latitude  = original->degreesLatitude_r15;
        auto longitude = original->degreesLongitude_r15;

        auto copy = lpp::redact_message(message, true);
        REQUIRE(copy);
        auto redacted = ha_location(copy);
        REQUIRE(redacted);
        CHECK(redacted->degreesLatitude_r15 == 0);
        CHECK(redacted->degreesLongitude_r15 == 0);
        CHECK(redacted->altitude_r15 == 0);

        auto velocity = [](lpp::Message const& m) -> Velocity const* {
            auto& ies = m->lpp_MessageBody->choice.c1.choice.provideLocationInformation
                            .criticalExtensions.choice.c1.choice.provideLocationInformation_r9;
            return ies.commonIEsProvideLocationInformation->velocityEstimate;
        };
        REQUIRE(velocity(message));
        REQUIRE(velocity(copy));
        REQUIRE(velocity(copy)->present == Velocity_PR_horizontalWithVerticalVelocity);
        CHECK(velocity(message)->choice.horizontalWithVerticalVelocity.horizontalSpeed != 0);
        CHECK(velocity(copy)->choice.horizontalWithVerticalVelocity.horizontalSpeed == 0);
        CHECK(velocity(copy)->choice.horizontalWithVerticalVelocity.bearing == 0);

        // The redacted copy must still be a valid, encodable message
        CHECK(!lpp::Session::encode_lpp_message(copy).empty());

        if (lpp::Session::jer_supported()) {
            HideIdentityScope scope{true};
            auto              json = lpp::Session::encode_lpp_message_jer(message);
            REQUIRE(test_utils::is_valid_json(json));
            CHECK(test_utils::json_scalar(json, "degreesLatitude-r15") == "0");
            CHECK(test_utils::json_scalar(json, "degreesLongitude-r15") == "0");
            CHECK(json.find(std::to_string(latitude)) == std::string::npos);
            CHECK(json.find(std::to_string(longitude)) == std::string::npos);
            CHECK(json.find("\"ha-GNSS-Metrics-r17\"") != std::string::npos);
        }

        // The original message is unchanged
        CHECK(original->degreesLatitude_r15 == latitude);
        CHECK(original->degreesLongitude_r15 == longitude);
        CHECK(lpp::Session::encode_lpp_message(message) == before);
    }

    TEST_CASE("assistance data is unchanged by redaction") {
        auto message = load_provide_assistance_data();
        REQUIRE(message);
        auto before = lpp::Session::encode_lpp_message(message);
        REQUIRE(!before.empty());

        for (auto hide : {false, true}) {
            CAPTURE(hide);
            auto copy = lpp::redact_message(message, hide);
            REQUIRE(copy);
            CHECK(lpp::Session::encode_lpp_message(copy) == before);
            HideIdentityScope scope{hide};
            (void)lpp::Session::encode_lpp_message_jer(message, true);
        }

        CHECK(lpp::Session::encode_lpp_message(message) == before);
    }

    TEST_CASE("positions are scrubbed when only keys are shown") {
        auto message = create_provide_location_information();
        REQUIRE(message);
        auto copy = lpp::redact_message(message, true, false);
        REQUIRE(copy);
        REQUIRE(ha_location(copy));
        CHECK(ha_location(copy)->degreesLatitude_r15 == 0);

        auto visible = lpp::redact_message(message, false, false);
        REQUIRE(visible);
        CHECK(ha_location(visible)->degreesLatitude_r15 ==
              ha_location(message)->degreesLatitude_r15);
    }

    TEST_CASE("null message") {
        CHECK(!lpp::redact_message(nullptr, true));
        CHECK(lpp::Session::encode_lpp_message_jer(nullptr).empty());
    }
}
