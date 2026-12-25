#include "minijson.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace wbm {
namespace json {

const Value* Value::find(const std::string& key) const {
    if (type != Type::Object) return nullptr;
    for (const auto& kv : obj) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

const Value* Value::at(size_t index) const {
    if (type != Type::Array || index >= arr.size()) return nullptr;
    return &arr[index];
}

std::string Value::stringOr(const std::string& key, const std::string& def) const {
    const Value* v = find(key);
    if (v == nullptr || v->type != Type::String) return def;
    return v->str;
}

long long Value::intOr(const std::string& key, long long def) const {
    const Value* v = find(key);
    if (v == nullptr || v->type != Type::Number) return def;
    return static_cast<long long>(v->number);
}

bool Value::boolOr(const std::string& key, bool def) const {
    const Value* v = find(key);
    if (v == nullptr || v->type != Type::Bool) return def;
    return v->boolean;
}

Value& Value::set(const std::string& key, Value value) {
    type = Type::Object;
    for (auto& kv : obj) {
        if (kv.first == key) {
            kv.second = std::move(value);
            return kv.second;
        }
    }
    obj.emplace_back(key, std::move(value));
    return obj.back().second;
}

Value& Value::set(const std::string& key, const std::string& value) {
    return set(key, makeString(value));
}

Value& Value::set(const std::string& key, const char* value) {
    return set(key, makeString(value == nullptr ? std::string() : std::string(value)));
}

Value& Value::set(const std::string& key, long long value) {
    Value v;
    v.type = Type::Number;
    v.number = static_cast<double>(value);
    v.raw = std::to_string(value);
    return set(key, std::move(v));
}

Value& Value::set(const std::string& key, bool value) {
    Value v;
    v.type = Type::Bool;
    v.boolean = value;
    return set(key, std::move(v));
}

Value Value::makeObject() {
    Value v;
    v.type = Type::Object;
    return v;
}

Value Value::makeArray() {
    Value v;
    v.type = Type::Array;
    return v;
}

Value Value::makeString(const std::string& text) {
    Value v;
    v.type = Type::String;
    v.str = text;
    return v;
}

namespace {

void appendUtf8(std::string& out, unsigned int cp) {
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

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

struct Parser {
    const std::string& text;
    size_t pos = 0;
    std::string error;
    int depth = 0;

    explicit Parser(const std::string& source) : text(source) {}

    bool fail(const std::string& message) {
        if (error.empty()) {
            error = message + "（偏移 " + std::to_string(pos) + "）";
        }
        return false;
    }

    void skipSpace() {
        while (pos < text.size()) {
            const char c = text[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else {
                break;
            }
        }
    }

    bool literal(const char* word) {
        const size_t len = std::strlen(word);
        if (text.compare(pos, len, word) != 0) return fail("非法字面量");
        pos += len;
        return true;
    }

    bool readHex4(unsigned int& value) {
        if (pos + 4 > text.size()) return fail("\\u 转义不完整");
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const int digit = hexDigit(text[pos++]);
            if (digit < 0) return fail("\\u 转义非法");
            value = (value << 4) | static_cast<unsigned int>(digit);
        }
        return true;
    }

    bool parseString(std::string& out) {
        if (pos >= text.size() || text[pos] != '"') return fail("期望字符串");
        ++pos;
        while (pos < text.size()) {
            const char c = text[pos++];
            if (c == '"') return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos >= text.size()) return fail("字符串转义不完整");
            const char esc = text[pos++];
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
                    unsigned int cp = 0;
                    if (!readHex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        const size_t save = pos;
                        if (pos + 6 <= text.size() && text[pos] == '\\' && text[pos + 1] == 'u') {
                            pos += 2;
                            unsigned int low = 0;
                            if (!readHex4(low)) {
                                pos = save;
                            } else if (low >= 0xDC00 && low <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                            } else {
                                pos = save;
                            }
                        }
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    return fail("未知转义字符");
            }
        }
        return fail("字符串未闭合");
    }

    bool parseNumber(Value& value) {
        const size_t start = pos;
        if (pos < text.size() && text[pos] == '-') ++pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        if (pos < text.size() && text[pos] == '.') {
            ++pos;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        }
        if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
            ++pos;
            if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) ++pos;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        }
        if (pos == start) return fail("非法数字");
        value.type = Type::Number;
        value.raw = text.substr(start, pos - start);
        value.number = std::strtod(value.raw.c_str(), nullptr);
        return true;
    }

    bool parseValue(Value& value) {
        if (depth > 64) return fail("JSON 嵌套过深");
        skipSpace();
        if (pos >= text.size()) return fail("意外的文本结尾");

        const char c = text[pos];
        if (c == '{') {
            ++pos;
            ++depth;
            value.type = Type::Object;
            skipSpace();
            if (pos < text.size() && text[pos] == '}') {
                ++pos;
                --depth;
                return true;
            }
            while (true) {
                skipSpace();
                std::string key;
                if (!parseString(key)) return false;
                skipSpace();
                if (pos >= text.size() || text[pos] != ':') return fail("期望冒号");
                ++pos;
                Value child;
                if (!parseValue(child)) return false;
                value.obj.emplace_back(key, std::move(child));
                skipSpace();
                if (pos < text.size() && text[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < text.size() && text[pos] == '}') {
                    ++pos;
                    --depth;
                    return true;
                }
                return fail("对象未闭合");
            }
        }
        if (c == '[') {
            ++pos;
            ++depth;
            value.type = Type::Array;
            skipSpace();
            if (pos < text.size() && text[pos] == ']') {
                ++pos;
                --depth;
                return true;
            }
            while (true) {
                Value child;
                if (!parseValue(child)) return false;
                value.arr.push_back(std::move(child));
                skipSpace();
                if (pos < text.size() && text[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < text.size() && text[pos] == ']') {
                    ++pos;
                    --depth;
                    return true;
                }
                return fail("数组未闭合");
            }
        }
        if (c == '"') {
            value.type = Type::String;
            return parseString(value.str);
        }
        if (c == 't') {
            value.type = Type::Bool;
            value.boolean = true;
            return literal("true");
        }
        if (c == 'f') {
            value.type = Type::Bool;
            value.boolean = false;
            return literal("false");
        }
        if (c == 'n') {
            value.type = Type::Null;
            return literal("null");
        }
        return parseNumber(value);
    }
};

void escapeTo(std::string& out, const std::string& text) {
    out.push_back('"');
    for (unsigned char c : text) {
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
                    char buf[8] = {0};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

void dumpTo(std::string& out, const Value& value, int indent, int level) {
    const bool pretty = indent > 0;
    const std::string pad = pretty ? std::string(static_cast<size_t>((level + 1) * indent), ' ') : std::string();
    const std::string padEnd = pretty ? std::string(static_cast<size_t>(level * indent), ' ') : std::string();

    switch (value.type) {
        case Type::Null: out += "null"; return;
        case Type::Bool: out += value.boolean ? "true" : "false"; return;
        case Type::Number: out += value.raw.empty() ? std::to_string(value.number) : value.raw; return;
        case Type::String: escapeTo(out, value.str); return;
        case Type::Array: {
            if (value.arr.empty()) {
                out += "[]";
                return;
            }
            out.push_back('[');
            for (size_t i = 0; i < value.arr.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (pretty) {
                    out.push_back('\n');
                    out += pad;
                }
                dumpTo(out, value.arr[i], indent, level + 1);
            }
            if (pretty) {
                out.push_back('\n');
                out += padEnd;
            }
            out.push_back(']');
            return;
        }
        case Type::Object: {
            if (value.obj.empty()) {
                out += "{}";
                return;
            }
            out.push_back('{');
            for (size_t i = 0; i < value.obj.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (pretty) {
                    out.push_back('\n');
                    out += pad;
                }
                escapeTo(out, value.obj[i].first);
                out.push_back(':');
                if (pretty) out.push_back(' ');
                dumpTo(out, value.obj[i].second, indent, level + 1);
            }
            if (pretty) {
                out.push_back('\n');
                out += padEnd;
            }
            out.push_back('}');
            return;
        }
    }
}

} // namespace

bool parse(const std::string& text, Value& out, std::string& error) {
    Parser parser(text);
    Value value;
    if (!parser.parseValue(value)) {
        error = parser.error;
        return false;
    }
    parser.skipSpace();
    if (parser.pos != text.size()) {
        error = "JSON 尾部存在多余内容（偏移 " + std::to_string(parser.pos) + "）";
        return false;
    }
    out = std::move(value);
    return true;
}

std::string dump(const Value& value, int indent) {
    std::string out;
    dumpTo(out, value, indent, 0);
    return out;
}

} // namespace json
} // namespace wbm
