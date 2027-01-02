#include "Json.h"

#include <cctype>
#include <cerrno>
#include <charconv>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <locale>
#include <sstream>

namespace topodia::json {

namespace {

const std::string& emptyString() {
    static const std::string s;
    return s;
}

const JsonArray& emptyArray() {
    static const JsonArray a;
    return a;
}

const JsonObject& emptyObject() {
    static const JsonObject o;
    return o;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

void dumpString(std::ostringstream& oss, const std::string& s) {
    oss << '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': oss << "\\\""; break;
            case '\\': oss << "\\\\"; break;
            case '\b': oss << "\\b"; break;
            case '\f': oss << "\\f"; break;
            case '\n': oss << "\\n"; break;
            case '\r': oss << "\\r"; break;
            case '\t': oss << "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    oss << buf;
                } else {
                    oss << static_cast<char>(c);
                }
                break;
        }
    }
    oss << '"';
}

void dumpImpl(std::ostringstream& oss, const JsonValue& val, int indent, int depth) {
    switch (val.type()) {
        case JsonValue::Type::Null:
            oss << "null";
            break;
        case JsonValue::Type::Bool:
            oss << (val.asBool() ? "true" : "false");
            break;
        case JsonValue::Type::Int:
            oss << val.asInt();
            break;
        case JsonValue::Type::Double: {
            const double d = val.asDouble();
            if (!std::isfinite(d)) {
                oss << "null";
            } else {
                std::ostringstream num;
                num.imbue(std::locale::classic());
                num.precision(15);
                num << d;
                oss << num.str();
            }
            break;
        }
        case JsonValue::Type::String:
            dumpString(oss, val.asString());
            break;
        case JsonValue::Type::Array: {
            const auto& arr = val.asArray();
            if (arr.empty()) {
                oss << "[]";
                break;
            }
            oss << '[';
            for (std::size_t i = 0; i < arr.size(); ++i) {
                if (i > 0) {
                    oss << ',';
                }
                if (indent > 0) {
                    oss << '\n' << std::string(static_cast<std::size_t>((depth + 1) * indent), ' ');
                }
                dumpImpl(oss, arr[i], indent, depth + 1);
            }
            if (indent > 0) {
                oss << '\n' << std::string(static_cast<std::size_t>(depth * indent), ' ');
            }
            oss << ']';
            break;
        }
        case JsonValue::Type::Object: {
            const auto& obj = val.asObject();
            if (obj.empty()) {
                oss << "{}";
                break;
            }
            oss << '{';
            bool first = true;
            for (const auto& [k, v] : obj) {
                if (!first) {
                    oss << ',';
                }
                first = false;
                if (indent > 0) {
                    oss << '\n' << std::string(static_cast<std::size_t>((depth + 1) * indent), ' ');
                }
                dumpString(oss, k);
                oss << (indent > 0 ? ": " : ":");
                dumpImpl(oss, v, indent, depth + 1);
            }
            if (indent > 0) {
                oss << '\n' << std::string(static_cast<std::size_t>(depth * indent), ' ');
            }
            oss << '}';
            break;
        }
    }
}

class Parser {
public:
    explicit Parser(const std::string& input) : input_(input) {}

    bool parseRoot(JsonValue& out, std::string& errorOut) {
        skipWhitespace();
        if (!parseValue(out, 0)) {
            errorOut = error_;
            return false;
        }
        skipWhitespace();
        if (pos_ != input_.size()) {
            setError("Unexpected trailing characters after JSON value.");
            errorOut = error_;
            return false;
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 256;

    const std::string& input_;
    std::size_t pos_ = 0;
    std::size_t line_ = 1;
    std::size_t col_ = 1;
    std::string error_;

    void advance(std::size_t count = 1) {
        for (std::size_t i = 0; i < count && pos_ < input_.size(); ++i) {
            if (input_[pos_] == '\n') {
                ++line_;
                col_ = 1;
            } else {
                ++col_;
            }
            ++pos_;
        }
    }

    void skipWhitespace() {
        while (pos_ < input_.size()) {
            const char c = input_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                advance();
            } else {
                break;
            }
        }
    }

    void setError(const std::string& msg) {
        if (error_.empty()) {
            error_ = "JSON parse error at line " + std::to_string(line_) +
                     ", column " + std::to_string(col_) + ": " + msg;
        }
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > kMaxDepth) {
            setError("Maximum nesting depth exceeded.");
            return false;
        }
        skipWhitespace();
        if (pos_ >= input_.size()) {
            setError("Unexpected end of input.");
            return false;
        }

        const char c = input_[pos_];
        if (c == 'n') return parseLiteral("null", JsonValue(nullptr), out);
        if (c == 't') return parseLiteral("true", JsonValue(true), out);
        if (c == 'f') return parseLiteral("false", JsonValue(false), out);
        if (c == '"') {
            std::string s;
            if (!parseString(s)) return false;
            out = JsonValue(std::move(s));
            return true;
        }
        if (c == '[') return parseArray(out, depth);
        if (c == '{') return parseObject(out, depth);
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parseNumber(out);
        }

        setError(std::string("Unexpected character '") + c + "'.");
        return false;
    }

    bool parseLiteral(const char* lit, const JsonValue& val, JsonValue& out) {
        for (const char* p = lit; *p != '\0'; ++p) {
            if (pos_ >= input_.size() || input_[pos_] != *p) {
                setError(std::string("Expected literal '") + lit + "'.");
                return false;
            }
            advance();
        }
        out = val;
        return true;
    }

    bool parseHex4(uint32_t& codeOut) {
        if (pos_ + 4 > input_.size()) {
            setError("Incomplete \\uXXXX escape sequence.");
            return false;
        }
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = input_[pos_];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
            else {
                setError("Invalid hex digit in \\uXXXX escape.");
                return false;
            }
            advance();
        }
        codeOut = val;
        return true;
    }

    bool parseString(std::string& out) {
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            setError("Expected '\"'.");
            return false;
        }
        advance();

        out.clear();
        while (pos_ < input_.size()) {
            const char c = input_[pos_];
            if (c == '"') {
                advance();
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                setError("Unescaped control character in string.");
                return false;
            }
            if (c == '\\') {
                advance();
                if (pos_ >= input_.size()) {
                    setError("Unterminated escape sequence.");
                    return false;
                }
                const char esc = input_[pos_];
                advance();
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parseHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (pos_ + 2 <= input_.size() &&
                                input_[pos_] == '\\' && input_[pos_ + 1] == 'u') {
                                advance(2);
                                uint32_t low = 0;
                                if (!parseHex4(low)) return false;
                                if (low >= 0xDC00 && low <= 0xDFFF) {
                                    cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                                } else {
                                    setError("Invalid UTF-16 surrogate pair.");
                                    return false;
                                }
                            } else {
                                setError("Unpaired high surrogate in string.");
                                return false;
                            }
                        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                            setError("Unpaired low surrogate in string.");
                            return false;
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default:
                        setError(std::string("Invalid escape '\\") + esc + "'.");
                        return false;
                }
            } else {
                out.push_back(c);
                advance();
            }
        }
        setError("Unterminated string literal.");
        return false;
    }

    bool parseNumber(JsonValue& out) {
        const std::size_t start = pos_;
        bool isFloat = false;

        if (input_[pos_] == '-') {
            advance();
        }
        if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
            setError("Invalid number format.");
            return false;
        }
        if (input_[pos_] == '0') {
            advance();
        } else {
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                advance();
            }
        }

        if (pos_ < input_.size() && input_[pos_] == '.') {
            isFloat = true;
            advance();
            if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                setError("Expected digits after decimal point.");
                return false;
            }
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                advance();
            }
        }

        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            isFloat = true;
            advance();
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
                advance();
            }
            if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                setError("Expected digits in exponent.");
                return false;
            }
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                advance();
            }
        }

        std::string token = input_.substr(start, pos_ - start);
        if (!isFloat) {
            char* endPtr = nullptr;
            errno = 0;
            const long long val = std::strtoll(token.c_str(), &endPtr, 10);
            if (errno == 0 && endPtr == token.c_str() + token.size()) {
                out = JsonValue(static_cast<int64_t>(val));
                return true;
            }
        }

        double val = 0.0;
        const auto end = token.data() + token.size();
        const auto result = std::from_chars(token.data(), end, val);
        if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(val)) {
            setError("Number out of range.");
            return false;
        }
        if (std::fpclassify(val) == FP_SUBNORMAL) {
            // from_chars accepts rounded subnormals. Preserve strtod's ERANGE
            // check without rejecting exact values or changing the global locale.
            const auto point = token.find('.');
            if (point != std::string::npos) {
                token.replace(point, 1, std::localeconv()->decimal_point);
            }
            char* endPtr = nullptr;
            errno = 0;
            std::strtod(token.c_str(), &endPtr);
            if (errno == ERANGE || endPtr != token.c_str() + token.size()) {
                setError("Number out of range.");
                return false;
            }
        }
        out = JsonValue(val);
        return true;
    }

    bool parseArray(JsonValue& out, int depth) {
        advance();  // '['
        JsonArray arr;
        skipWhitespace();
        if (pos_ < input_.size() && input_[pos_] == ']') {
            advance();
            out = JsonValue(std::move(arr));
            return true;
        }

        while (true) {
            JsonValue elem;
            if (!parseValue(elem, depth + 1)) return false;
            arr.push_back(std::move(elem));
            skipWhitespace();
            if (pos_ >= input_.size()) {
                setError("Unterminated array.");
                return false;
            }
            if (input_[pos_] == ']') {
                advance();
                out = JsonValue(std::move(arr));
                return true;
            }
            if (input_[pos_] != ',') {
                setError("Expected ',' or ']' in array.");
                return false;
            }
            advance();
        }
    }

    bool parseObject(JsonValue& out, int depth) {
        advance();  // '{'
        JsonObject obj;
        skipWhitespace();
        if (pos_ < input_.size() && input_[pos_] == '}') {
            advance();
            out = JsonValue(std::move(obj));
            return true;
        }

        while (true) {
            skipWhitespace();
            std::string key;
            if (!parseString(key)) return false;
            skipWhitespace();
            if (pos_ >= input_.size() || input_[pos_] != ':') {
                setError("Expected ':' after object key.");
                return false;
            }
            advance();
            JsonValue val;
            if (!parseValue(val, depth + 1)) return false;
            obj[std::move(key)] = std::move(val);
            skipWhitespace();
            if (pos_ >= input_.size()) {
                setError("Unterminated object.");
                return false;
            }
            if (input_[pos_] == '}') {
                advance();
                out = JsonValue(std::move(obj));
                return true;
            }
            if (input_[pos_] != ',') {
                setError("Expected ',' or '}' in object.");
                return false;
            }
            advance();
        }
    }
};

}  // namespace

JsonValue::Type JsonValue::type() const {
    return static_cast<Type>(data_.index());
}

bool JsonValue::asBool(bool fallback) const {
    if (const auto* b = std::get_if<bool>(&data_)) {
        return *b;
    }
    return fallback;
}

int64_t JsonValue::asInt(int64_t fallback) const {
    if (const auto* i = std::get_if<int64_t>(&data_)) {
        return *i;
    }
    if (const auto* d = std::get_if<double>(&data_)) {
        return static_cast<int64_t>(*d);
    }
    return fallback;
}

double JsonValue::asDouble(double fallback) const {
    if (const auto* d = std::get_if<double>(&data_)) {
        return *d;
    }
    if (const auto* i = std::get_if<int64_t>(&data_)) {
        return static_cast<double>(*i);
    }
    return fallback;
}

const std::string& JsonValue::asString() const {
    if (const auto* s = std::get_if<std::string>(&data_)) {
        return *s;
    }
    return emptyString();
}

const JsonArray& JsonValue::asArray() const {
    if (const auto* a = std::get_if<JsonArray>(&data_)) {
        return *a;
    }
    return emptyArray();
}

const JsonObject& JsonValue::asObject() const {
    if (const auto* o = std::get_if<JsonObject>(&data_)) {
        return *o;
    }
    return emptyObject();
}

JsonObject& JsonValue::mutableObject() {
    if (!isObject()) {
        data_ = JsonObject{};
    }
    return std::get<JsonObject>(data_);
}

const JsonValue* JsonValue::find(const std::string& key) const {
    const auto* obj = std::get_if<JsonObject>(&data_);
    if (!obj) {
        return nullptr;
    }
    auto it = obj->find(key);
    return it != obj->end() ? &it->second : nullptr;
}

JsonValue& JsonValue::operator[](const std::string& key) {
    return mutableObject()[key];
}

std::string JsonValue::dump(int indent) const {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    dumpImpl(oss, *this, indent, 0);
    return oss.str();
}

bool JsonValue::parse(const std::string& text, JsonValue& out, std::string& errorOut) {
    Parser parser(text);
    return parser.parseRoot(out, errorOut);
}

}  // namespace topodia::json
