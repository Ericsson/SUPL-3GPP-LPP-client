#pragma once
#include <string>

// A SUPL ULP PDU encoded as a single line of JSON (see `supl-jer` output format)
struct SuplJerMessage {
    std::string line;

    SuplJerMessage() = default;
    explicit SuplJerMessage(std::string value) : line(std::move(value)) {}

    SuplJerMessage(SuplJerMessage const&)            = default;
    SuplJerMessage(SuplJerMessage&&)                 = default;
    SuplJerMessage& operator=(SuplJerMessage const&) = default;
    SuplJerMessage& operator=(SuplJerMessage&&)      = default;
};

namespace streamline {
template <typename T>
struct TypeName;

template <>
struct TypeName<SuplJerMessage> {
    static char const* name() { return "SuplJerMessage"; }
};
}  // namespace streamline
