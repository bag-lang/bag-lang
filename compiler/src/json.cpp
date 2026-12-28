// Shared bounded JSON reader for hosted tooling (LSP and project manifests).
#include "json.hpp"

#include <limits>
#include <utility>

namespace bag {
namespace {

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

void append_utf8(std::string &out, unsigned int cp) {
    // RFC 3629: unpaired UTF-16 surrogates are not valid Unicode scalar values; emit U+FFFD (A3-L01).
    if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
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

class BoundedJsonParser {
public:
    BoundedJsonParser(std::string_view src, JsonLimits limits, std::string *err)
        : src_(src), limits_(limits), err_(err) {}

    bool parse(JsonValue &out) {
        if (src_.size() > limits_.max_bytes) {
            return fail("JSON input exceeds size limit");
        }
        skip_ws();
        if (!parse_val(out)) return false;
        skip_ws();
        if (pos_ != src_.size()) {
            return fail("unexpected trailing characters in JSON");
        }
        return true;
    }

private:
    std::string_view src_;
    JsonLimits limits_;
    std::string *err_;
    std::size_t pos_ = 0;
    int depth_ = 0;

    bool fail(std::string msg) {
        if (err_) *err_ = std::move(msg);
        return false;
    }

    void skip_ws() {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                pos_++;
            } else {
                break;
            }
        }
    }

    bool parse_val(JsonValue &out) {
        skip_ws();
        if (pos_ >= src_.size()) return fail("unexpected end of JSON input");
        const char c = src_[pos_];
        if (c == '{' || c == '[') {
            if (depth_ >= limits_.max_depth) {
                return fail("JSON nesting exceeds depth limit");
            }
            depth_++;
            const bool ok = (c == '{') ? parse_obj(out) : parse_arr(out);
            depth_--;
            return ok;
        }
        if (c == '"') {
            out = JsonValue{};
            out.kind = JsonValue::Kind::String;
            return parse_str(out.str_val);
        }
        if (c == 't' && src_.substr(pos_, 4) == "true") {
            out = JsonValue{};
            out.kind = JsonValue::Kind::Bool;
            out.bool_val = true;
            pos_ += 4;
            return true;
        }
        if (c == 'f' && src_.substr(pos_, 5) == "false") {
            out = JsonValue{};
            out.kind = JsonValue::Kind::Bool;
            out.bool_val = false;
            pos_ += 5;
            return true;
        }
        if (c == 'n' && src_.substr(pos_, 4) == "null") {
            out = JsonValue{};
            out.kind = JsonValue::Kind::Null;
            pos_ += 4;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_num(out);
        }
        return fail(std::string("unexpected character '") + c + "' in JSON");
    }

    bool parse_num(JsonValue &out) {
        out = JsonValue{};
        out.kind = JsonValue::Kind::Int;
        bool neg = false;
        if (src_[pos_] == '-') {
            neg = true;
            pos_++;
        }
        if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
            return fail("invalid number in JSON");
        }
        unsigned long long v = 0;
        bool overflow = false;
        if (src_[pos_] == '0') {
            pos_++;
            // RFC 8259 §6: leading zeros are not permitted.
            if (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                return fail("leading zero not permitted in JSON number");
            }
        } else {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                const unsigned digit = static_cast<unsigned>(src_[pos_] - '0');
                if (v > (std::numeric_limits<unsigned long long>::max() - digit) / 10ULL) {
                    overflow = true;
                } else {
                    v = v * 10ULL + digit;
                }
                pos_++;
            }
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            out.kind = JsonValue::Kind::Float;
            pos_++;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return fail("missing fractional digits in JSON number");
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') pos_++;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            out.kind = JsonValue::Kind::Float;
            pos_++;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) pos_++;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return fail("missing exponent digits in JSON number");
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') pos_++;
        }
        if (out.kind == JsonValue::Kind::Int) {
            constexpr unsigned long long kMaxPos = static_cast<unsigned long long>(std::numeric_limits<long long>::max());
            constexpr unsigned long long kMaxNeg = kMaxPos + 1ULL;
            if (overflow || (!neg && v > kMaxPos) || (neg && v > kMaxNeg)) {
                out.kind = JsonValue::Kind::Float;
                out.int_val = 0;
            } else if (neg) {
                out.int_val = (v == kMaxNeg) ? std::numeric_limits<long long>::min() : -static_cast<long long>(v);
            } else {
                out.int_val = static_cast<long long>(v);
            }
        } else {
            out.int_val = 0;
        }
        return true;
    }

    bool parse_hex4(unsigned int &out) {
        if (pos_ + 4 > src_.size()) return fail("incomplete \\uXXXX escape in JSON string");
        unsigned int v = 0;
        for (int k = 0; k < 4; k++) {
            const int h = hex_val(src_[pos_++]);
            if (h < 0) return fail("invalid hex digit in \\uXXXX escape");
            v = (v << 4) | static_cast<unsigned int>(h);
        }
        out = v;
        return true;
    }

    bool parse_str(std::string &out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return fail("expected '\"' in JSON");
        pos_++;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return fail("unterminated escape in JSON string");
                const char e = src_[pos_++];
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
                    unsigned int u1 = 0;
                    if (!parse_hex4(u1)) return false;
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu && pos_ + 2 <= src_.size() &&
                        src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                        const std::size_t saved = pos_;
                        pos_ += 2;
                        unsigned int u2 = 0;
                        if (!parse_hex4(u2)) return false;
                        if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                            const unsigned int cp = 0x10000u + ((u1 - 0xD800u) << 10) + (u2 - 0xDC00u);
                            append_utf8(out, cp);
                        } else {
                            // Not a valid low surrogate: rewind so the second \uXXXX is parsed normally.
                            pos_ = saved;
                            append_utf8(out, u1);
                        }
                    } else {
                        append_utf8(out, u1);
                    }
                    break;
                }
                default:
                    return fail("invalid escape in JSON string");
                }
            } else {
                // RFC 8259 §7: unescaped control characters U+0000..U+001F are prohibited in strings (A3-L02).
                if (static_cast<unsigned char>(c) < 0x20u) {
                    return fail("unescaped control character in JSON string");
                }
                out.push_back(c);
            }
        }
        return fail("unterminated JSON string");
    }

    bool parse_arr(JsonValue &out) {
        out = JsonValue{};
        out.kind = JsonValue::Kind::Array;
        pos_++;  // '['
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            pos_++;
            return true;
        }
        while (pos_ < src_.size()) {
            JsonValue elem;
            if (!parse_val(elem)) return false;
            out.arr_val.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= src_.size()) return fail("unterminated JSON array");
            if (src_[pos_] == ',') {
                pos_++;
                continue;
            }
            if (src_[pos_] == ']') {
                pos_++;
                return true;
            }
            return fail("expected ',' or ']' in JSON array");
        }
        return fail("unterminated JSON array");
    }

    bool parse_obj(JsonValue &out) {
        out = JsonValue{};
        out.kind = JsonValue::Kind::Object;
        pos_++;  // '{'
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            pos_++;
            return true;
        }
        while (pos_ < src_.size()) {
            skip_ws();
            std::string key;
            if (!parse_str(key)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                return fail("expected ':' after object key in JSON");
            }
            pos_++;
            JsonValue val;
            if (!parse_val(val)) return false;
            out.obj_val.push_back(JsonMember{std::move(key), std::move(val)});
            skip_ws();
            if (pos_ >= src_.size()) return fail("unterminated JSON object");
            if (src_[pos_] == ',') {
                pos_++;
                continue;
            }
            if (src_[pos_] == '}') {
                pos_++;
                return true;
            }
            return fail("expected ',' or '}' in JSON object");
        }
        return fail("unterminated JSON object");
    }
};

}  // namespace

const JsonValue *JsonValue::get(std::string_view key) const {
    if (kind != Kind::Object) return nullptr;
    for (const auto &m : obj_val) {
        if (m.key == key) return &m.value;
    }
    return nullptr;
}

std::string JsonValue::get_str(std::string_view key, std::string_view def) const {
    const JsonValue *v = get(key);
    if (!v || v->kind != Kind::String) return std::string(def);
    return v->str_val;
}

long long JsonValue::get_int(std::string_view key, long long def) const {
    const JsonValue *v = get(key);
    if (!v || v->kind != Kind::Int) return def;
    return v->int_val;
}

bool parse_json(std::string_view src, JsonValue &out, std::string *err, JsonLimits limits) {
    BoundedJsonParser parser(src, limits, err);
    return parser.parse(out);
}

}  // namespace bag
