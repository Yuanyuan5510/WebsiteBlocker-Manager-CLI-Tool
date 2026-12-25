#include "sha256.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <bcrypt.h>

#include <vector>

namespace wbm {

namespace {

std::string toHex(const unsigned char* data, size_t len) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kDigits[(data[i] >> 4) & 0x0F]);
        out.push_back(kDigits[data[i] & 0x0F]);
    }
    return out;
}

class HashContext {
public:
    ~HashContext() {
        if (hash_ != nullptr) BCryptDestroyHash(hash_);
        if (alg_ != nullptr) BCryptCloseAlgorithmProvider(alg_, 0);
    }

    bool open(std::string& error) {
        NTSTATUS st = BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        if (!BCRYPT_SUCCESS(st)) {
            error = "BCryptOpenAlgorithmProvider 失败：" + std::to_string(static_cast<long>(st));
            return false;
        }
        DWORD hashLen = 0;
        DWORD resultLen = 0;
        st = BCryptGetProperty(alg_, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen),
                               sizeof(hashLen), &resultLen, 0);
        if (!BCRYPT_SUCCESS(st) || hashLen == 0) {
            error = "BCryptGetProperty 失败";
            return false;
        }
        hashLength_ = hashLen;
        st = BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0);
        if (!BCRYPT_SUCCESS(st)) {
            error = "BCryptCreateHash 失败：" + std::to_string(static_cast<long>(st));
            return false;
        }
        return true;
    }

    bool update(const void* data, size_t len, std::string& error) {
        if (len == 0) return true;
        NTSTATUS st = BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)),
                                     static_cast<ULONG>(len), 0);
        if (!BCRYPT_SUCCESS(st)) {
            error = "BCryptHashData 失败：" + std::to_string(static_cast<long>(st));
            return false;
        }
        return true;
    }

    bool finish(std::string& hexLower, std::string& error) {
        std::vector<unsigned char> digest(hashLength_, 0);
        NTSTATUS st = BCryptFinishHash(hash_, digest.data(), static_cast<ULONG>(digest.size()), 0);
        if (!BCRYPT_SUCCESS(st)) {
            error = "BCryptFinishHash 失败：" + std::to_string(static_cast<long>(st));
            return false;
        }
        hexLower = toHex(digest.data(), digest.size());
        return true;
    }

private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    DWORD hashLength_ = 0;
};

} // namespace

bool sha256Buffer(const std::string& data, std::string& hexLower) {
    HashContext ctx;
    std::string error;
    if (!ctx.open(error)) return false;
    if (!ctx.update(data.data(), data.size(), error)) return false;
    return ctx.finish(hexLower, error);
}

bool sha256File(const std::wstring& path, std::string& hexLower, std::string& error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "无法打开文件进行校验，错误码 " + std::to_string(GetLastError());
        return false;
    }

    HashContext ctx;
    if (!ctx.open(error)) {
        CloseHandle(file);
        return false;
    }

    std::vector<char> buffer(64 * 1024);
    while (true) {
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            error = "读取文件失败，错误码 " + std::to_string(GetLastError());
            CloseHandle(file);
            return false;
        }
        if (read == 0) break;
        if (!ctx.update(buffer.data(), read, error)) {
            CloseHandle(file);
            return false;
        }
    }
    CloseHandle(file);
    return ctx.finish(hexLower, error);
}

} // namespace wbm
