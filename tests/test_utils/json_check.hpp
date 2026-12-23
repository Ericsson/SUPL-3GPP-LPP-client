#pragma once
#include <cstddef>
#include <string>

namespace test_utils {

// Minimal strict JSON (RFC 8259) validator. Returns true if `text` is exactly one JSON value,
// optionally surrounded by whitespace. On failure `error_offset` is set to the offending offset.
class JsonChecker {
public:
    explicit JsonChecker(std::string const& text) : mText(text), mPos(0) {}

    bool check(size_t* error_offset = nullptr) {
        skip_ws();
        auto ok = value(0);
        skip_ws();
        if (ok && mPos != mText.size()) ok = false;
        if (!ok && error_offset) *error_offset = mPos;
        return ok;
    }

private:
    bool eof() const { return mPos >= mText.size(); }
    char peek() const { return eof() ? '\0' : mText[mPos]; }

    void skip_ws() {
        while (!eof() && (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r'))
            mPos++;
    }

    bool literal(char const* word) {
        for (auto p = word; *p; p++, mPos++) {
            if (peek() != *p) return false;
        }
        return true;
    }

    static bool is_hex(char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }

    bool string() {
        if (peek() != '"') return false;
        mPos++;
        while (!eof()) {
            auto c = static_cast<unsigned char>(mText[mPos]);
            if (c == '"') {
                mPos++;
                return true;
            } else if (c < 0x20) {
                return false;
            } else if (c == '\\') {
                mPos++;
                auto e = peek();
                if (e == 'u') {
                    mPos++;
                    for (int i = 0; i < 4; i++, mPos++) {
                        if (!is_hex(peek())) return false;
                    }
                    continue;
                }
                if (e != '"' && e != '\\' && e != '/' && e != 'b' && e != 'f' && e != 'n' &&
                    e != 'r' && e != 't')
                    return false;
            }
            mPos++;
        }
        return false;
    }

    bool digits() {
        auto start = mPos;
        while (!eof() && peek() >= '0' && peek() <= '9')
            mPos++;
        return mPos > start;
    }

    bool number() {
        if (peek() == '-') mPos++;
        if (peek() == '0') {
            mPos++;
        } else if (!digits()) {
            return false;
        }
        if (peek() == '.') {
            mPos++;
            if (!digits()) return false;
        }
        if (peek() == 'e' || peek() == 'E') {
            mPos++;
            if (peek() == '+' || peek() == '-') mPos++;
            if (!digits()) return false;
        }
        return true;
    }

    bool array(int depth) {
        mPos++;
        skip_ws();
        if (peek() == ']') {
            mPos++;
            return true;
        }
        for (;;) {
            skip_ws();
            if (!value(depth + 1)) return false;
            skip_ws();
            if (peek() == ',') {
                mPos++;
            } else if (peek() == ']') {
                mPos++;
                return true;
            } else {
                return false;
            }
        }
    }

    bool object(int depth) {
        mPos++;
        skip_ws();
        if (peek() == '}') {
            mPos++;
            return true;
        }
        for (;;) {
            skip_ws();
            if (!string()) return false;
            skip_ws();
            if (peek() != ':') return false;
            mPos++;
            skip_ws();
            if (!value(depth + 1)) return false;
            skip_ws();
            if (peek() == ',') {
                mPos++;
            } else if (peek() == '}') {
                mPos++;
                return true;
            } else {
                return false;
            }
        }
    }

    bool value(int depth) {
        if (depth > 256) return false;
        switch (peek()) {
        case '{': return object(depth);
        case '[': return array(depth);
        case '"': return string();
        case 't': return literal("true");
        case 'f': return literal("false");
        case 'n': return literal("null");
        default: return number();
        }
    }

    std::string const& mText;
    size_t             mPos;
};

inline bool is_valid_json(std::string const& text, size_t* error_offset = nullptr) {
    return JsonChecker{text}.check(error_offset);
}

// Return the raw text of the first value following `"key":` (minified JSON), up to the next ',',
// '}' or ']'. Only meant for scalar values. Empty if not found.
inline std::string json_scalar(std::string const& text, std::string const& key) {
    auto needle = "\"" + key + "\":";
    auto pos    = text.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    auto end = text.find_first_of(",}]", pos);
    if (end == std::string::npos) return {};
    return text.substr(pos, end - pos);
}

}  // namespace test_utils
