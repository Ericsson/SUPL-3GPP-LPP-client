#include "lpp.hpp"

#include <sstream>

#include <loglet/loglet.hpp>
#include <lpp/session.hpp>

#ifdef INCLUDE_GENERATOR_RTCM
#include <generator/rtcm/generator.hpp>
#endif

LOGLET_MODULE2(p, lpp);
#undef LOGLET_CURRENT_MODULE
#define LOGLET_CURRENT_MODULE &LOGLET_MODULE_REF2(p, lpp)

void LppXerOutput::inspect(streamline::System&, DataType const& message, uint64_t tag) NOEXCEPT {
    VSCOPE_FUNCTION();
    auto xer_message = lpp::Session::encode_lpp_message_xer(message);
    auto data        = reinterpret_cast<uint8_t const*>(xer_message.c_str());
    auto size        = xer_message.size();

    for (auto const& output : mOutput.outputs) {
        if (!output.lpp_xer_support()) continue;
        if (!output.accept_tag(tag)) {
            XVERBOSEF(OUTPUT_PRINT_MODULE, "lpp-xer: tag %s not accepted: %s",
                      output.tag_name(tag).c_str(), output.reject_reason(tag).c_str());
            continue;
        }
        XDEBUGF(OUTPUT_PRINT_MODULE, "lpp-xer: (%zd bytes) tag=%llX", size, tag);
        ASSERT(output.stage, "stage is null");
        output.stage->write(OUTPUT_FORMAT_LPP_XER, data, size);
    }
}

void LppUperOutput::inspect(streamline::System&, DataType const& message, uint64_t tag) NOEXCEPT {
    VSCOPE_FUNCTION();
    auto buffer = lpp::Session::encode_lpp_message(message);
    if (buffer.empty()) return;

    auto data = reinterpret_cast<uint8_t const*>(buffer.data());
    auto size = buffer.size();

    for (auto const& output : mOutput.outputs) {
        if (!output.lpp_uper_support()) continue;
        if (!output.accept_tag(tag)) {
            XVERBOSEF(OUTPUT_PRINT_MODULE, "lpp-uper: tag %s not accepted: %s",
                      output.tag_name(tag).c_str(), output.reject_reason(tag).c_str());
            continue;
        }
        XDEBUGF(OUTPUT_PRINT_MODULE, "lpp-uper: (%zd bytes) tag=%llX", size, tag);
        ASSERT(output.stage, "stage is null");
        output.stage->write(OUTPUT_FORMAT_LPP_UPER, data, size);
    }
}

void LppUperRawOutput::inspect(streamline::System&, DataType const& payload,
                               uint64_t tag) NOEXCEPT {
    VSCOPE_FUNCTION();
    auto data = payload.data.data();
    auto size = payload.data.size();

    for (auto const& output : mOutput.outputs) {
        if (!output.lpp_uper_raw_support()) continue;
        if (!output.accept_tag(tag)) {
            XVERBOSEF(OUTPUT_PRINT_MODULE, "lpp-uper-raw: tag %s not accepted: %s",
                      output.tag_name(tag).c_str(), output.reject_reason(tag).c_str());
            continue;
        }
        XDEBUGF(OUTPUT_PRINT_MODULE, "lpp-uper-raw: (%zd bytes) tag=%llX", size, tag);
        ASSERT(output.stage, "stage is null");
        output.stage->write(OUTPUT_FORMAT_LPP_UPER_RAW, data, size);
    }
}

void LppJerOutput::inspect(streamline::System&, DataType const& message, uint64_t tag) NOEXCEPT {
    VSCOPE_FUNCTION();
    auto line = lpp::Session::encode_lpp_message_jer(message);
    if (line.empty()) {
        XDEBUGF(OUTPUT_PRINT_MODULE, "lpp-jer: failed to encode message");
        return;
    }
    line.push_back('\n');
    auto data = reinterpret_cast<uint8_t const*>(line.data());
    auto size = line.size();

    for (auto const& output : mOutput.outputs) {
        if (!output.lpp_jer_support()) continue;
        if (!output.accept_tag(tag)) {
            XVERBOSEF(OUTPUT_PRINT_MODULE, "lpp-jer: tag %s not accepted: %s",
                      output.tag_name(tag).c_str(), output.reject_reason(tag).c_str());
            continue;
        }
        XDEBUGF(OUTPUT_PRINT_MODULE, "lpp-jer: (%zd bytes) tag=%llX", size, tag);
        ASSERT(output.stage, "stage is null");
        output.stage->write(OUTPUT_FORMAT_LPP_JER, data, size);
    }
}

void SuplJerOutput::inspect(streamline::System&, DataType const& message, uint64_t tag) NOEXCEPT {
    VSCOPE_FUNCTION();
    auto data = reinterpret_cast<uint8_t const*>(message.line.data());
    auto size = message.line.size();

    for (auto const& output : mOutput.outputs) {
        if (!output.supl_jer_support()) continue;
        if (!output.accept_tag(tag)) {
            XVERBOSEF(OUTPUT_PRINT_MODULE, "supl-jer: tag %s not accepted: %s",
                      output.tag_name(tag).c_str(), output.reject_reason(tag).c_str());
            continue;
        }
        XDEBUGF(OUTPUT_PRINT_MODULE, "supl-jer: (%zd bytes) tag=%llX", size, tag);
        ASSERT(output.stage, "stage is null");
        output.stage->write(OUTPUT_FORMAT_SUPL_JER, data, size);
    }
}
