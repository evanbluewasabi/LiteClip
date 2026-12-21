#pragma once
// Minimal JSON value, parser and serializer for the local configuration file.
// Strict RFC 8259 parsing with depth and size limits; no external dependency.

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace lc::json {

class Value;
using Array = std::vector<Value>;
using Object = std::vector<std::pair<std::string, Value>>;  // insertion-ordered

class Value {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : v_(b) {}
    Value(double d) : v_(d) {}
    Value(int i) : v_(static_cast<double>(i)) {}
    Value(int64_t i) : v_(static_cast<double>(i)) {}
    Value(const char* s) : v_(std::string(s)) {}
    Value(std::string s) : v_(std::move(s)) {}
    Value(Array a) : v_(std::make_shared<Array>(std::move(a))) {}
    Value(Object o) : v_(std::make_shared<Object>(std::move(o))) {}

    Type type() const;
    bool isNull() const { return type() == Type::Null; }
    bool isBool() const { return type() == Type::Bool; }
    bool isNumber() const { return type() == Type::Number; }
    bool isString() const { return type() == Type::String; }
    bool isArray() const { return type() == Type::Array; }
    bool isObject() const { return type() == Type::Object; }

    bool asBool(bool def = false) const;
    double asNumber(double def = 0) const;
    const std::string& asString() const;  // empty string if not a string
    const Array& asArray() const;          // empty array if not an array
    const Object& asObject() const;        // empty object if not an object

    // Object helpers. find returns nullptr when absent or when this is not an object.
    const Value* find(std::string_view key) const;
    void set(std::string key, Value v);   // converts this value to an object if needed
    void push(Value v);                   // converts this value to an array if needed

private:
    std::variant<std::monostate, bool, double, std::string, std::shared_ptr<Array>, std::shared_ptr<Object>> v_;
};

struct ParseError {
    size_t offset = 0;
    std::string message;
};

struct ParseLimits {
    size_t maxBytes = 4 * 1024 * 1024;
    int maxDepth = 64;
};

// Returns the parsed value, or std::nullopt and fills err.
std::optional<Value> Parse(std::string_view text, ParseError* err = nullptr, ParseLimits limits = {});
std::string Serialize(const Value& v, bool pretty = true);

}  // namespace lc::json
