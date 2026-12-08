#pragma once
#include <cstdint>
#include <vector>

struct LppRawPayload {
    std::vector<uint8_t> data;

    LppRawPayload() = default;
    LppRawPayload(uint8_t const* buf, size_t len) : data(buf, buf + len) {}

    LppRawPayload(LppRawPayload const&)            = default;
    LppRawPayload(LppRawPayload&&)                 = default;
    LppRawPayload& operator=(LppRawPayload const&) = default;
    LppRawPayload& operator=(LppRawPayload&&)      = default;
};

namespace streamline {
template <typename T>
struct TypeName;

template <>
struct TypeName<LppRawPayload> {
    static char const* name() { return "LppRawPayload"; }
};
}  // namespace streamline
