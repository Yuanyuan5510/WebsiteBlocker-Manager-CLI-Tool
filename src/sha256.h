#pragma once

#include <string>

namespace wbm {

// SHA-256（BCrypt / CNG 实现），输出 64 位小写十六进制
bool sha256Buffer(const std::string& data, std::string& hexLower);
bool sha256File(const std::wstring& path, std::string& hexLower, std::string& error);

} // namespace wbm
