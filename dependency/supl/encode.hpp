#pragma once
#include <supl/pos.hpp>
#include <supl/posinit.hpp>
#include <supl/session.hpp>
#include <supl/start.hpp>

#include <functional>
#include <utility>

struct ULP_PDU;

namespace supl {

class EncodedMessage {
public:
    EncodedMessage() : mBuffer(nullptr), mSize(0) {}
    explicit EncodedMessage(uint8_t* buffer, size_t size) : mBuffer(buffer), mSize(size) {}
    ~EncodedMessage() { delete[] mBuffer; }

    EncodedMessage(EncodedMessage const&)      = delete;
    EncodedMessage& operator=(EncodedMessage&) = delete;

    EncodedMessage(EncodedMessage&& other) noexcept : mBuffer(other.mBuffer), mSize(other.mSize) {
        other.mBuffer = nullptr;
        other.mSize   = 0;
    }
    EncodedMessage& operator=(EncodedMessage&& other) noexcept {
        if (this != &other) {
            delete[] mBuffer;
            mBuffer       = other.mBuffer;
            mSize         = other.mSize;
            other.mBuffer = nullptr;
            other.mSize   = 0;
        }
        return *this;
    }

    NODISCARD uint8_t const* data() const { return mBuffer; }
    NODISCARD size_t         size() const { return mSize; }

private:
    uint8_t* mBuffer;
    size_t   mSize;
};

// Called with the PDU after it has been encoded
using PduObserver = std::function<void(ULP_PDU const&)>;

EncodedMessage encode(Version version, Session::SET& set, Session::SLP& slp, const START& message,
                      PduObserver const& observer);
EncodedMessage encode(Version version, Session::SET& set, Session::SLP& slp, const POSINIT& message,
                      PduObserver const& observer);
EncodedMessage encode(Version version, Session::SET& set, Session::SLP& slp, const POS& message,
                      PduObserver const& observer);

}  // namespace supl
