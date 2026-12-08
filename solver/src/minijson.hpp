// Minimal JSON parser / serializer for the heat solver (C++17, no deps).
// Supports objects, arrays, strings (incl. \uXXXX surrogate pairs -> UTF-8),
// numbers, true/false/null. Chinese text may arrive as raw UTF-8 or escapes.
#pragma once

#include <cmath>
#include <cstdint>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace minijson {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<Value> array;
    std::map<std::string, Value> object;

    bool isNull() const { return type == Null; }
    const Value* find(const std::string& key) const {
        if (type != Object) return nullptr;
        auto it = object.find(key);
        return it == object.end() ? nullptr : &it->second;
    }
    double num(double dflt = 0.0) const { return type == Number ? number : dflt; }
    long long integer(long long dflt = 0) const {
        if (type != Number) return dflt;
        return static_cast<long long>(std::llround(number));
    }
    bool boolean_(bool dflt = false) const { return type == Bool ? boolean : dflt; }
    const std::string& str(const std::string& dflt = "") const {
        return type == String ? string : dflt;
    }
    const std::vector<Value>& arr() const { return array; }
};

class ParseError : public std::runtime_error {
public:
    explicit ParseError(const std::string& msg) : std::runtime_error(msg) {}
};

namespace detail {

inline void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class Parser {
public:
    explicit Parser(const std::string& text) : s_(text) {}

    Value parse() {
        skipWs();
        Value v = parseValue();
        skipWs();
        if (pos_ != s_.size()) {
            throw ParseError("trailing characters at offset " + std::to_string(pos_));
        }
        return v;
    }

private:
    const std::string& s_;
    size_t pos_ = 0;

    [[noreturn]] void fail(const std::string& msg) {
        throw ParseError(msg + " at offset " + std::to_string(pos_));
    }

    char peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }
    char get() {
        if (pos_ >= s_.size()) throw ParseError("unexpected end of input");
        return s_[pos_++];
    }

    void skipWs() {
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
            else break;
        }
    }

    void expect(char c) {
        skipWs();
        if (peek() != c) fail(std::string("expected '") + c + "'");
        ++pos_;
    }

    Value parseValue() {
        skipWs();
        if (pos_ >= s_.size()) fail("expected value");
        char c = peek();
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '"') {
            Value v;
            v.type = Value::String;
            v.string = parseString();
            return v;
        }
        if (c == 't' || c == 'f') return parseBool();
        if (c == 'n') return parseNull();
        return parseNumber();
    }

    Value parseObject() {
        expect('{');
        Value v;
        v.type = Value::Object;
        skipWs();
        if (peek() == '}') { ++pos_; return v; }
        while (true) {
            skipWs();
            if (peek() != '"') fail("expected string key");
            std::string key = parseString();
            expect(':');
            Value val = parseValue();
            v.object.emplace(std::move(key), std::move(val));
            skipWs();
            char c = get();
            if (c == ',') continue;
            if (c == '}') break;
            fail("expected ',' or '}'");
        }
        return v;
    }

    Value parseArray() {
        expect('[');
        Value v;
        v.type = Value::Array;
        skipWs();
        if (peek() == ']') { ++pos_; return v; }
        while (true) {
            v.array.push_back(parseValue());
            skipWs();
            char c = get();
            if (c == ',') continue;
            if (c == ']') break;
            fail("expected ',' or ']'");
        }
        return v;
    }

    Value parseBool() {
        if (s_.compare(pos_, 4, "true") == 0) { pos_ += 4; Value v; v.type = Value::Bool; v.boolean = true; return v; }
        if (s_.compare(pos_, 5, "false") == 0) { pos_ += 5; Value v; v.type = Value::Bool; v.boolean = false; return v; }
        fail("invalid literal");
    }

    Value parseNull() {
        if (s_.compare(pos_, 4, "null") == 0) { pos_ += 4; return Value{}; }
        fail("invalid literal");
    }

    unsigned parseHex4() {
        if (pos_ + 4 > s_.size()) fail("bad \\u escape");
        unsigned code = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            code <<= 4;
            if (c >= '0' && c <= '9') code |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') code |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') code |= static_cast<unsigned>(c - 'A' + 10);
            else fail("bad hex digit in \\u escape");
        }
        return code;
    }

    std::string parseString() {
        if (get() != '"') fail("expected opening quote");
        std::string out;
        while (true) {
            if (pos_ >= s_.size()) fail("unterminated string");
            char c = s_[pos_++];
            if (c == '"') break;
            if (c == '\\') {
                char e = get();
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = parseHex4();
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            // high surrogate: expect \u low surrogate
                            if (pos_ + 6 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                                pos_ += 2;
                                uint32_t lo = parseHex4();
                                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                } else {
                                    appendUtf8(out, cp);
                                    cp = lo;
                                }
                            }
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: fail("bad escape sequence");
                }
            } else {
                out.push_back(c);
            }
        }
        return out;
    }

    Value parseNumber() {
        size_t start = pos_;
        if (peek() == '-') ++pos_;
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') ++pos_;
            else break;
        }
        std::string token = s_.substr(start, pos_ - start);
        try {
            Value v;
            v.type = Value::Number;
            v.number = std::stod(token);
            return v;
        } catch (...) {
            fail("invalid number '" + token + "'");
        }
    }
};

inline void writeString(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));  // raw UTF-8 passes through
                }
        }
    }
    out.push_back('"');
}

inline void writeNumber(std::string& out, double x) {
    if (std::isnan(x)) { out += "null"; return; }
    if (std::isinf(x)) { out += x < 0 ? "-1e999" : "1e999"; return; }
    char buf[32];
    // 10 significant digits is plenty for trial results while staying compact.
    int n = std::snprintf(buf, sizeof(buf), "%.10g", x);
    out.append(buf, static_cast<size_t>(n));
}

inline void writeValue(std::string& out, const Value& v, int indent, bool pretty) {
    const std::string pad(pretty ? static_cast<size_t>(indent * 2) : 0, ' ');
    const std::string childPad(pretty ? static_cast<size_t>((indent + 1) * 2) : 0, ' ');
    const std::string nl = pretty ? "\n" : "";
    switch (v.type) {
        case Value::Null: out += "null"; break;
        case Value::Bool: out += v.boolean ? "true" : "false"; break;
        case Value::Number: writeNumber(out, v.number); break;
        case Value::String: writeString(out, v.string); break;
        case Value::Array: {
            if (v.array.empty()) { out += "[]"; break; }
            out += '[';
            bool first = true;
            for (const Value& item : v.array) {
                if (!first) out += ',';
                first = false;
                out += nl + childPad;
                writeValue(out, item, indent + 1, pretty);
            }
            out += nl + pad + ']';
            break;
        }
        case Value::Object: {
            if (v.object.empty()) { out += "{}"; break; }
            out += '{';
            bool first = true;
            for (const auto& [k, val] : v.object) {
                if (!first) out += ',';
                first = false;
                out += nl + childPad;
                writeString(out, k);
                out += ':';
                if (pretty) out.push_back(' ');
                writeValue(out, val, indent + 1, pretty);
            }
            out += nl + pad + '}';
            break;
        }
    }
}

}  // namespace detail

inline Value parse(const std::string& text) { return detail::Parser(text).parse(); }

inline std::string stringify(const Value& v, bool pretty = true) {
    std::string out;
    out.reserve(4096);
    detail::writeValue(out, v, 0, pretty);
    if (pretty) out.push_back('\n');
    return out;
}

// ---- convenient builders ----
inline Value JObj() { Value v; v.type = Value::Object; return v; }
inline Value JArr() { Value v; v.type = Value::Array; return v; }
inline Value JNum(double x) { Value v; v.type = Value::Number; v.number = x; return v; }
inline Value JBool(bool x) { Value v; v.type = Value::Bool; v.boolean = x; return v; }
inline Value JStr(const std::string& x) { Value v; v.type = Value::String; v.string = x; return v; }

}  // namespace minijson
