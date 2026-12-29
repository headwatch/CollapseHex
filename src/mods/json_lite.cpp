#include "mods/json_lite.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace ch::json {

namespace {

constexpr int kMaxDepth = 32;
constexpr size_t kMaxInputBytes = 16u * 1024u * 1024u;

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class Parser {
public:
    explicit Parser(const std::string& src) : s_(src) {}

    bool parse_root(JsonValue& out) {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        if (pos_ != s_.size()) {
            return fail("Trailing characters after JSON value");
        }
        return true;
    }

    const std::string& error() const { return err_; }

private:
    bool fail(const char* msg) {
        if (err_.empty()) {
            err_ = std::string(msg) + " at byte " + std::to_string(pos_);
        }
        return false;
    }

    void skip_ws() {
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxDepth) return fail("JSON nesting depth exceeded");
        skip_ws();
        if (pos_ >= s_.size()) return fail("Unexpected end of JSON");

        char c = s_[pos_];
        if (c == '{') return parse_object(out, depth);
        if (c == '[') return parse_array(out, depth);
        if (c == '"') {
            std::string str;
            if (!parse_string(str)) return false;
            out = JsonValue::make_string(std::move(str));
            return true;
        }
        if (c == 't') return parse_literal("true", JsonValue::make_bool(true), out);
        if (c == 'f') return parse_literal("false", JsonValue::make_bool(false), out);
        if (c == 'n') return parse_literal("null", JsonValue::make_null(), out);
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        return fail("Unexpected token");
    }

    bool parse_literal(const char* lit, JsonValue val, JsonValue& out) {
        size_t len = 0;
        while (lit[len] != '\0') ++len;
        if (s_.compare(pos_, len, lit) != 0) return fail("Invalid literal");
        pos_ += len;
        out = std::move(val);
        return true;
    }

    bool parse_hex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) return fail("Incomplete \\u escape");
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + c - 'A');
            else return fail("Invalid hex digit in \\u escape");
        }
        out = v;
        return true;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return fail("Expected '\"'");
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) return fail("Unescaped control character in string");
            if (c == '\\') {
                if (pos_ >= s_.size()) return fail("Unterminated escape");
                char e = s_[pos_++];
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
                        if (!parse_hex4(cp)) return false;
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                                pos_ += 2;
                                uint32_t lo = 0;
                                if (!parse_hex4(lo)) return false;
                                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                                } else {
                                    return fail("Invalid low surrogate");
                                }
                            } else {
                                return fail("Missing low surrogate");
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        return fail("Invalid escape character");
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        return fail("Unterminated string");
    }

    bool parse_number(JsonValue& out) {
        size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return fail("Invalid number");
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            return fail("Invalid number");
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return fail("Invalid fraction");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return fail("Invalid exponent");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        std::string slice = s_.substr(start, pos_ - start);
        char* endp = nullptr;
        double d = std::strtod(slice.c_str(), &endp);
        if (endp == slice.c_str() || !std::isfinite(d)) return fail("Number out of range");
        out = JsonValue::make_number(d);
        return true;
    }

    bool parse_array(JsonValue& out, int depth) {
        ++pos_; // skip '['
        out = JsonValue::make_array();
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parse_value(elem, depth + 1)) return false;
            out.arr_val.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= s_.size()) return fail("Unterminated array");
            if (s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return fail("Expected ',' or ']'");
        }
    }

    bool parse_object(JsonValue& out, int depth) {
        ++pos_; // skip '{'
        out = JsonValue::make_object();
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') return fail("Expected ':'");
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth + 1)) return false;
            out.set(key, std::move(val));
            skip_ws();
            if (pos_ >= s_.size()) return fail("Unterminated object");
            if (s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return fail("Expected ',' or '}'");
        }
    }

    const std::string& s_;
    size_t pos_ = 0;
    std::string err_;
};

void escape_string(std::string& out, const std::string& s) {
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
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void write_indent(std::string& out, int level) {
    for (int i = 0; i < level * 2; ++i) out.push_back(' ');
}

void stringify_impl(const JsonValue& val, bool pretty, int indent, std::string& out) {
    switch (val.type) {
        case JsonValue::Type::Null:
            out += "null";
            break;
        case JsonValue::Type::Bool:
            out += val.bool_val ? "true" : "false";
            break;
        case JsonValue::Type::Number: {
            if (!std::isfinite(val.num_val)) {
                out += "null";
                break;
            }
            char buf[64];
            double iv = std::trunc(val.num_val);
            if (iv == val.num_val && std::abs(val.num_val) < 9007199254740992.0) {
                std::snprintf(buf, sizeof(buf), "%.0f", val.num_val);
            } else {
                std::snprintf(buf, sizeof(buf), "%.8g", val.num_val);
            }
            out += buf;
            break;
        }
        case JsonValue::Type::String:
            escape_string(out, val.str_val);
            break;
        case JsonValue::Type::Array:
            if (val.arr_val.empty()) {
                out += "[]";
                break;
            }
            out.push_back('[');
            if (pretty) out.push_back('\n');
            for (size_t i = 0; i < val.arr_val.size(); ++i) {
                if (pretty) write_indent(out, indent + 1);
                stringify_impl(val.arr_val[i], pretty, indent + 1, out);
                if (i + 1 < val.arr_val.size()) out.push_back(',');
                if (pretty) out.push_back('\n');
            }
            if (pretty) write_indent(out, indent);
            out.push_back(']');
            break;
        case JsonValue::Type::Object:
            if (val.obj_val.empty()) {
                out += "{}";
                break;
            }
            out.push_back('{');
            if (pretty) out.push_back('\n');
            for (size_t i = 0; i < val.obj_val.size(); ++i) {
                if (pretty) write_indent(out, indent + 1);
                escape_string(out, val.obj_val[i].first);
                out += pretty ? ": " : ":";
                stringify_impl(val.obj_val[i].second, pretty, indent + 1, out);
                if (i + 1 < val.obj_val.size()) out.push_back(',');
                if (pretty) out.push_back('\n');
            }
            if (pretty) write_indent(out, indent);
            out.push_back('}');
            break;
    }
}

} // namespace

bool parse(const std::string& text, JsonValue& out, std::string* err) {
    if (text.size() > kMaxInputBytes) {
        if (err) *err = "JSON input exceeds maximum allowed size";
        return false;
    }
    Parser p(text);
    bool ok = p.parse_root(out);
    if (!ok && err) *err = p.error();
    return ok;
}

std::string stringify(const JsonValue& val, bool pretty, int indent) {
    std::string out;
    stringify_impl(val, pretty, indent, out);
    return out;
}

} // namespace ch::json
