#include "semver.h"

#include <cctype>

namespace wbm {

namespace {

bool allDigits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool parseNumber(const std::string& s, int& out) {
    if (!allDigits(s) || s.size() > 9) return false;
    out = 0;
    for (char c : s) out = out * 10 + (c - '0');
    return true;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> parts;
    std::string current;
    for (char c : s) {
        if (c == sep) {
            parts.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    parts.push_back(current);
    return parts;
}

int comparePre(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    if (a.empty() && b.empty()) return 0;
    if (a.empty()) return 1;   // 正式版高于预发布
    if (b.empty()) return -1;
    const size_t n = a.size() < b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; ++i) {
        const bool na = allDigits(a[i]);
        const bool nb = allDigits(b[i]);
        if (na && nb && a[i].size() <= 18 && b[i].size() <= 18) {
            const long long va = std::stoll(a[i]);
            const long long vb = std::stoll(b[i]);
            if (va != vb) return va < vb ? -1 : 1;
        } else if (na && nb) {
            if (a[i].size() != b[i].size()) return a[i].size() < b[i].size() ? -1 : 1;
            const int cmp = a[i].compare(b[i]);
            if (cmp != 0) return cmp < 0 ? -1 : 1;
        } else if (na != nb) {
            return na ? -1 : 1;  // 数字标识优先级更低
        } else {
            const int cmp = a[i].compare(b[i]);
            if (cmp != 0) return cmp < 0 ? -1 : 1;
        }
    }
    if (a.size() == b.size()) return 0;
    return a.size() < b.size() ? -1 : 1;
}

} // namespace

bool parseVersion(const std::string& text, Version& out) {
    std::string s = normalizeTag(text);
    if (s.empty()) return false;

    std::string build;
    const size_t plus = s.find('+');
    if (plus != std::string::npos) {
        build = s.substr(plus + 1);
        s = s.substr(0, plus);
        if (build.empty()) return false;
    }

    std::string pre;
    const size_t dash = s.find('-');
    if (dash != std::string::npos) {
        pre = s.substr(dash + 1);
        s = s.substr(0, dash);
        if (pre.empty()) return false;
    }

    const std::vector<std::string> parts = split(s, '.');
    if (parts.size() != 3) return false;

    Version v;
    if (!parseNumber(parts[0], v.major)) return false;
    if (!parseNumber(parts[1], v.minor)) return false;
    if (!parseNumber(parts[2], v.patch)) return false;

    if (!pre.empty()) {
        for (const std::string& id : split(pre, '.')) {
            if (id.empty()) return false;
            for (char c : id) {
                if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-')) return false;
            }
            v.pre.push_back(id);
        }
    }
    v.build = build;
    out = v;
    return true;
}

std::string normalizeTag(const std::string& tag) {
    std::string s = tag;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
    return s;
}

int compareVersion(const Version& a, const Version& b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    return comparePre(a.pre, b.pre);
}

bool isStableVersion(const Version& v) {
    return v.pre.empty();
}

bool validConstraint(const std::string& constraint) {
    const std::string text = constraint;
    if (text.find("||") != std::string::npos) return false;
    if (text.empty()) return false;
    if (text == "*") return true;

    std::string token;
    for (size_t i = 0; i <= text.size(); ++i) {
        const char c = (i < text.size()) ? text[i] : ' ';
        if (c == ' ' || c == '\t') {
            if (token.empty()) continue;
            std::string versionText = token;
            if (versionText == "^" || versionText == "~" || versionText == ">=" ||
                versionText == "<=" || versionText == ">" || versionText == "<" ||
                versionText == "=") {
                // 单独出现的运算符非法
                return false;
            }
            if (versionText.compare(0, 2, ">=") == 0 || versionText.compare(0, 2, "<=") == 0) {
                versionText = versionText.substr(2);
            } else if (versionText[0] == '^' || versionText[0] == '~' ||
                       versionText[0] == '>' || versionText[0] == '<' ||
                       versionText[0] == '=') {
                versionText = versionText.substr(1);
            }
            Version v;
            if (!parseVersion(versionText, v)) return false;
            token.clear();
        } else {
            token.push_back(c);
        }
    }
    return true;
}

} // namespace wbm
