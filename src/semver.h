#pragma once

#include <string>
#include <vector>

namespace wbm {

struct Version {
    int major = 0;
    int minor = 0;
    int patch = 0;
    std::vector<std::string> pre;  // 预发布标识
    std::string build;             // 构建元数据，不参与比较
};

// 严格 semver：MAJOR.MINOR.PATCH[-pre][+build]，允许前导 v/V
bool parseVersion(const std::string& text, Version& out);

// 去掉前导 v/V 后的版本文本
std::string normalizeTag(const std::string& tag);

// -1 / 0 / 1
int compareVersion(const Version& a, const Version& b);

bool isStableVersion(const Version& v);

// 校验依赖约束语法（§8.1）：*、^x.y.z、~x.y.z、比较符组合；v1 不允许 ||
bool validConstraint(const std::string& constraint);

} // namespace wbm
