#pragma once

#include <string>
#include <utility>
#include <vector>

namespace wbm {
namespace json {

enum class Type { Null, Bool, Number, String, Array, Object };

// 轻量 JSON DOM，覆盖 manifest / state / GitHub Releases 响应等结构
struct Value {
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string raw;  // 数字原文，保证序列化不失真
    std::string str;  // 字符串值
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    const Value* find(const std::string& key) const;
    const Value* at(size_t index) const;

    std::string stringOr(const std::string& key, const std::string& def) const;
    long long intOr(const std::string& key, long long def) const;
    bool boolOr(const std::string& key, bool def) const;

    Value& set(const std::string& key, Value value);
    Value& set(const std::string& key, const std::string& value);
    Value& set(const std::string& key, const char* value);
    Value& set(const std::string& key, long long value);
    Value& set(const std::string& key, bool value);

    static Value makeObject();
    static Value makeArray();
    static Value makeString(const std::string& text);
};

bool parse(const std::string& text, Value& out, std::string& error);

// indent <= 0 输出紧凑格式，否则按缩进美化
std::string dump(const Value& value, int indent = 0);

} // namespace json
} // namespace wbm
