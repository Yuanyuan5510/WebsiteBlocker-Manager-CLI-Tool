#include "state.h"
#include "util.h"

#include <cstdlib>
#include <string>

namespace wbm {

std::wstring backendStateFilePath() {
    std::wstring dir = joinPath(joinPath(getAppDataDir(), L"WebsiteBlocker"), L"manager");
    return joinPath(dir, L"backend.ini");
}

bool loadBackendState(BackendState& state) {
    std::string content;
    if (!readFileUtf8(backendStateFilePath(), content)) return false;

    BackendState parsed;
    size_t lineStart = 0;
    while (lineStart <= content.size()) {
        size_t lineEnd = content.find_first_of("\r\n", lineStart);
        if (lineEnd == std::string::npos) lineEnd = content.size();
        std::string line = trim(content.substr(lineStart, lineEnd - lineStart));
        lineStart = lineEnd + 1;

        if (line.empty() || line[0] == '[' || line[0] == '#' || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = trim(line.substr(0, eq));
        std::string value = trim(line.substr(eq + 1));

        if (key == "exe_path") {
            parsed.exePath = widen(value);
        } else if (key == "app_path") {
            parsed.appPath = value;
        } else if (key == "version") {
            parsed.version = value;
        } else if (key == "bitness") {
            parsed.bitness = std::atoi(value.c_str());
        } else if (key == "registered_at") {
            parsed.registeredAt = value;
        } else if (key == "last_check") {
            parsed.lastCheck = value;
        }
    }

    if (parsed.exePath.empty()) return false;
    state = parsed;
    return true;
}

bool saveBackendState(const BackendState& state) {
    std::wstring path = backendStateFilePath();
    if (!ensureDirectory(dirName(path))) return false;

    std::string data;
    data += "[backend]\n";
    data += "exe_path=" + narrow(state.exePath) + "\n";
    data += "app_path=" + state.appPath + "\n";
    data += "version=" + state.version + "\n";
    data += "bitness=" + std::to_string(state.bitness) + "\n";
    data += "registered_at=" + state.registeredAt + "\n";
    data += "last_check=" + state.lastCheck + "\n";
    return writeFileUtf8(path, data);
}

} // namespace wbm
