#include "json.h"

#include <cctype>
#include <cstdlib>
#include <string>

namespace wbm {

namespace {

void appendUtf8(std::string& out, unsigned int cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// 定位 "key" 之后的冒号，返回冒号后第一个位置；失败返回 npos
size_t findValueStart(const std::string& json, const std::string& key) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return std::string::npos;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return std::string::npos;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    return pos;
}

} // namespace

bool jsonGetString(const std::string& json, const std::string& key, std::string& out) {
    size_t pos = findValueStart(json, key);
    if (pos == std::string::npos || pos >= json.size() || json[pos] != '"') return false;
    ++pos;

    std::string value;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '"') {
            out = value;
            return true;
        }
        if (c == '\\' && pos < json.size()) {
            char esc = json[pos++];
            switch (esc) {
                case '"': value.push_back('"'); break;
                case '\\': value.push_back('\\'); break;
                case '/': value.push_back('/'); break;
                case 'b': value.push_back('\b'); break;
                case 'f': value.push_back('\f'); break;
                case 'n': value.push_back('\n'); break;
                case 'r': value.push_back('\r'); break;
                case 't': value.push_back('\t'); break;
                case 'u': {
                    if (pos + 4 <= json.size()) {
                        unsigned int cp = static_cast<unsigned int>(
                            std::strtoul(json.substr(pos, 4).c_str(), nullptr, 16));
                        pos += 4;
                        appendUtf8(value, cp);
                    }
                    break;
                }
                default: value.push_back(esc); break;
            }
        } else {
            value.push_back(c);
        }
    }
    return false;
}

bool jsonGetNumber(const std::string& json, const std::string& key, long long& out) {
    size_t pos = findValueStart(json, key);
    if (pos == std::string::npos || pos >= json.size()) return false;

    const char* start = json.c_str() + pos;
    char* end = nullptr;
    long long value = std::strtoll(start, &end, 10);
    if (end == start) return false;
    out = value;
    return true;
}

} // namespace wbm
