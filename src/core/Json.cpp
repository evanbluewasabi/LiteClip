#include "core/Json.h"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace lc::json {

Value::Type Value::type() const {
    switch (v_.index()) {
        case 0: return Type::Null;
        case 1: return Type::Bool;
        case 2: return Type::Number;
        case 3: return Type::String;
        case 4: return Type::Array;
        default: return Type::Object;
    }
}

bool Value::asBool(bool def) const { return isBool() ? std::get<bool>(v_) : def; }
double Value::asNumber(double def) const { return isNumber() ? std::get<double>(v_) : def; }

const std::string& Value::asString() const {
    static const std::string empty;
    return isString() ? std::get<std::string>(v_) : empty;
}

const Array& Value::asArray() const {
    static const Array empty;
    return isArray() ? *std::get<std::shared_ptr<Array>>(v_) : empty;
}

const Object& Value::asObject() const {
    static const Object empty;
    return isObject() ? *std::get<std::shared_ptr<Object>>(v_) : empty;
}

const Value* Value::find(std::string_view key) const {
    if (!isObject()) return nullptr;
    for (const auto& [k, v] : *std::get<std::shared_ptr<Object>>(v_))
        if (k == key) return &v;
    return nullptr;
}

void Value::set(std::string key, Value v) {
    if (!isObject()) v_ = std::make_shared<Object>();
    auto& obj = *std::get<std::shared_ptr<Object>>(v_);
    for (auto& [k, existing] : obj) {
        if (k == key) { existing = std::move(v); return; }
    }
    obj.emplace_back(std::move(key), std::move(v));
}

void Value::push(Value v) {
    if (!isArray()) v_ = std::make_shared<Array>();
    std::get<std::shared_ptr<Array>>(v_)->push_back(std::move(v));
}

namespace {

class Parser {
public:
    Parser(std::string_view text, ParseLimits limits) : s_(text), limits_(limits) {}

    std::optional<Value> Run(ParseError* err) {
        if (s_.size() > limits_.maxBytes) return Fail(err, "document exceeds size limit");
        // Skip a UTF-8 byte order mark if present.
        if (s_.size() >= 3 && static_cast<unsigned char>(s_[0]) == 0xEF && static_cast<unsigned char>(s_[1]) == 0xBB &&
            static_cast<unsigned char>(s_[2]) == 0xBF)
            pos_ = 3;
        Value v;
        if (!ParseValue(v, 0)) return Fail(err, error_);
        SkipWs();
        if (pos_ != s_.size()) return Fail(err, "trailing characters after document");
        return v;
    }

private:
    std::optional<Value> Fail(ParseError* err, const std::string& msg) {
        if (err) { err->offset = pos_; err->message = msg; }
        return std::nullopt;
    }

    bool Error(const char* msg) { if (error_.empty()) error_ = msg; return false; }

    void SkipWs() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_;
    }

    bool Literal(std::string_view lit) {
        if (s_.substr(pos_, lit.size()) != lit) return Error("invalid literal");
        pos_ += lit.size();
        return true;
    }

    bool ParseValue(Value& out, int depth) {
        if (depth > limits_.maxDepth) return Error("nesting too deep");
        SkipWs();
        if (pos_ >= s_.size()) return Error("unexpected end of input");
        const char c = s_[pos_];
        switch (c) {
            case 'n': if (!Literal("null")) return false; out = Value(); return true;
            case 't': if (!Literal("true")) return false; out = Value(true); return true;
            case 'f': if (!Literal("false")) return false; out = Value(false); return true;
            case '"': { std::string str; if (!ParseString(str)) return false; out = Value(std::move(str)); return true; }
            case '[': return ParseArray(out, depth);
            case '{': return ParseObject(out, depth);
            default:
                if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber(out);
                return Error("unexpected character");
        }
    }

    bool ParseNumber(Value& out) {
        const size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return Error("invalid number");
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            return Error("invalid number");
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return Error("invalid fraction");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return Error("invalid exponent");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        double d = 0;
        const auto r = std::from_chars(s_.data() + start, s_.data() + pos_, d);
        if (r.ec != std::errc() || !std::isfinite(d)) return Error("number out of range");
        out = Value(d);
        return true;
    }

    static void AppendUtf8(std::string& s, uint32_t cp) {
        if (cp < 0x80) {
            s.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool Hex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) return Error("truncated unicode escape");
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = s_[pos_++];
            out <<= 4;
            if (h >= '0' && h <= '9') out |= static_cast<uint32_t>(h - '0');
            else if (h >= 'a' && h <= 'f') out |= static_cast<uint32_t>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') out |= static_cast<uint32_t>(h - 'A' + 10);
            else return Error("invalid unicode escape");
        }
        return true;
    }

    bool ParseString(std::string& out) {
        ++pos_;  // opening quote
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (c == '"') { ++pos_; return true; }
            if (c < 0x20) return Error("control character in string");
            if (c != '\\') { out.push_back(static_cast<char>(c)); ++pos_; continue; }
            ++pos_;
            if (pos_ >= s_.size()) return Error("truncated escape");
            const char e = s_[pos_++];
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
                    uint32_t cp = 0;
                    if (!Hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') return Error("unpaired surrogate");
                        pos_ += 2;
                        uint32_t lo = 0;
                        if (!Hex4(lo)) return false;
                        if (lo < 0xDC00 || lo > 0xDFFF) return Error("invalid low surrogate");
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return Error("unpaired surrogate");
                    }
                    AppendUtf8(out, cp);
                    break;
                }
                default: return Error("invalid escape");
            }
        }
        return Error("unterminated string");
    }

    bool ParseArray(Value& out, int depth) {
        ++pos_;
        Array arr;
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; out = Value(std::move(arr)); return true; }
        for (;;) {
            Value item;
            if (!ParseValue(item, depth + 1)) return false;
            arr.push_back(std::move(item));
            SkipWs();
            if (pos_ >= s_.size()) return Error("unterminated array");
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == ']') { ++pos_; out = Value(std::move(arr)); return true; }
            return Error("expected , or ] in array");
        }
    }

    bool ParseObject(Value& out, int depth) {
        ++pos_;
        Object obj;
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; out = Value(std::move(obj)); return true; }
        for (;;) {
            SkipWs();
            if (pos_ >= s_.size() || s_[pos_] != '"') return Error("expected string key");
            std::string key;
            if (!ParseString(key)) return false;
            SkipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') return Error("expected : after key");
            ++pos_;
            Value v;
            if (!ParseValue(v, depth + 1)) return false;
            // Duplicate keys: last one wins (RFC 8259 leaves this to the implementation).
            bool replaced = false;
            for (auto& [k, existing] : obj)
                if (k == key) { existing = std::move(v); replaced = true; break; }
            if (!replaced) obj.emplace_back(std::move(key), std::move(v));
            SkipWs();
            if (pos_ >= s_.size()) return Error("unterminated object");
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == '}') { ++pos_; out = Value(std::move(obj)); return true; }
            return Error("expected , or } in object");
        }
    }

    std::string_view s_;
    ParseLimits limits_;
    size_t pos_ = 0;
    std::string error_;
};

void SerializeString(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

void SerializeValue(std::string& out, const Value& v, bool pretty, int indent) {
    auto newline = [&](int level) {
        if (!pretty) return;
        out.push_back('\n');
        out.append(static_cast<size_t>(level) * 2, ' ');
    };
    switch (v.type()) {
        case Value::Type::Null: out += "null"; break;
        case Value::Type::Bool: out += v.asBool() ? "true" : "false"; break;
        case Value::Type::Number: {
            const double d = v.asNumber();
            char buf[64];
            if (std::floor(d) == d && std::fabs(d) < 9.007199254740992e15) {
                snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(d));
            } else {
                const auto r = std::to_chars(buf, buf + sizeof(buf) - 1, d);
                *r.ptr = '\0';
            }
            out += buf;
            break;
        }
        case Value::Type::String: SerializeString(out, v.asString()); break;
        case Value::Type::Array: {
            const Array& a = v.asArray();
            out.push_back('[');
            for (size_t i = 0; i < a.size(); ++i) {
                if (i) out.push_back(',');
                newline(indent + 1);
                SerializeValue(out, a[i], pretty, indent + 1);
            }
            if (!a.empty()) newline(indent);
            out.push_back(']');
            break;
        }
        case Value::Type::Object: {
            const Object& o = v.asObject();
            out.push_back('{');
            for (size_t i = 0; i < o.size(); ++i) {
                if (i) out.push_back(',');
                newline(indent + 1);
                SerializeString(out, o[i].first);
                out += pretty ? ": " : ":";
                SerializeValue(out, o[i].second, pretty, indent + 1);
            }
            if (!o.empty()) newline(indent);
            out.push_back('}');
            break;
        }
    }
}

}  // namespace

std::optional<Value> Parse(std::string_view text, ParseError* err, ParseLimits limits) {
    return Parser(text, limits).Run(err);
}

std::string Serialize(const Value& v, bool pretty) {
    std::string out;
    SerializeValue(out, v, pretty, 0);
    if (pretty) out.push_back('\n');
    return out;
}

}  // namespace lc::json
