#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace railweave::json {

class JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

/// 轻量级纯 C++ JSON 值表示，区分 int64_t 与 double 以保障时刻/ID 精度。
class JsonValue {
public:
    enum class Type {
        Null,
        Bool,
        Int,
        Double,
        String,
        Array,
        Object
    };

    using Storage = std::variant<
        std::nullptr_t,
        bool,
        int64_t,
        double,
        std::string,
        JsonArray,
        JsonObject>;

    JsonValue() : data_(nullptr) {}
    JsonValue(std::nullptr_t) : data_(nullptr) {}
    JsonValue(bool b) : data_(b) {}
    JsonValue(int i) : data_(static_cast<int64_t>(i)) {}
    JsonValue(int64_t i) : data_(i) {}
    JsonValue(double d) : data_(d) {}
    JsonValue(const char* s) : data_(std::string(s ? s : "")) {}
    JsonValue(std::string s) : data_(std::move(s)) {}
    JsonValue(JsonArray arr) : data_(std::move(arr)) {}
    JsonValue(JsonObject obj) : data_(std::move(obj)) {}

    static JsonValue array() { return JsonValue(JsonArray{}); }
    static JsonValue object() { return JsonValue(JsonObject{}); }

    Type type() const;
    bool isNull() const { return type() == Type::Null; }
    bool isBool() const { return type() == Type::Bool; }
    bool isInt() const { return type() == Type::Int; }
    bool isDouble() const { return type() == Type::Double; }
    bool isNumber() const { return isInt() || isDouble(); }
    bool isString() const { return type() == Type::String; }
    bool isArray() const { return type() == Type::Array; }
    bool isObject() const { return type() == Type::Object; }

    bool asBool(bool fallback = false) const;
    int64_t asInt(int64_t fallback = 0) const;
    double asDouble(double fallback = 0.0) const;
    const std::string& asString() const;
    const JsonArray& asArray() const;
    JsonArray& mutableArray();
    const JsonObject& asObject() const;
    JsonObject& mutableObject();

    const JsonValue* find(const std::string& key) const;
    JsonValue& operator[](const std::string& key);

    /// 序列化为 JSON 字符串（indent <= 0 输出紧凑格式）。
    std::string dump(int indent = 2) const;

    /// 从 JSON 文本解析，失败时写入 errorOut 并返回 false。
    static bool parse(const std::string& text, JsonValue& out, std::string& errorOut);

private:
    Storage data_;
};

}  // namespace railweave::json
