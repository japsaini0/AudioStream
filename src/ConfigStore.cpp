#include "ConfigStore.h"
#include "ComHelpers.h"

#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <variant>
#include <vector>

namespace audiostream {

namespace {

struct JsonValue;
using JsonObject = std::map<std::string, JsonValue>;
using JsonArray = std::vector<JsonValue>;

struct JsonValue {
    std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> data{ nullptr };
};

class JsonParser {
public:
    explicit JsonParser(const std::string& input) : src_(input) {}

    bool parse(JsonValue& out) {
        skipWhitespace();
        if (!parseValue(out)) {
            return false;
        }
        skipWhitespace();
        return pos_ == src_.size();
    }

private:
    void skipWhitespace() {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    bool match(char expected) {
        skipWhitespace();
        if (pos_ < src_.size() && src_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool parseValue(JsonValue& out) {
        skipWhitespace();
        if (pos_ >= src_.size()) {
            return false;
        }
        char ch = src_[pos_];
        if (ch == '{') {
            return parseObject(out);
        }
        if (ch == '[') {
            return parseArray(out);
        }
        if (ch == '"') {
            std::string s;
            if (!parseString(s)) {
                return false;
            }
            out.data = std::move(s);
            return true;
        }
        if (ch == 't' && src_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (ch == 'f' && src_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (ch == 'n' && src_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) {
            return parseNumber(out);
        }
        return false;
    }

    bool parseObject(JsonValue& out) {
        ++pos_;
        JsonObject obj;
        skipWhitespace();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            out.data = std::move(obj);
            return true;
        }
        while (true) {
            skipWhitespace();
            std::string key;
            if (!parseString(key)) {
                return false;
            }
            if (!match(':')) {
                return false;
            }
            JsonValue val;
            if (!parseValue(val)) {
                return false;
            }
            obj[std::move(key)] = std::move(val);
            skipWhitespace();
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            if (!match(',')) {
                return false;
            }
        }
    }

    bool parseArray(JsonValue& out) {
        ++pos_;
        JsonArray arr;
        skipWhitespace();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            out.data = std::move(arr);
            return true;
        }
        while (true) {
            JsonValue val;
            if (!parseValue(val)) {
                return false;
            }
            arr.push_back(std::move(val));
            skipWhitespace();
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            if (!match(',')) {
                return false;
            }
        }
    }

    static void appendCodePointUtf8(uint32_t cp, std::string& out) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parseHex4(uint32_t& out) {
        if (pos_ + 4 > src_.size()) {
            return false;
        }
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') {
                val |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                val |= static_cast<uint32_t>(10 + c - 'a');
            } else if (c >= 'A' && c <= 'F') {
                val |= static_cast<uint32_t>(10 + c - 'A');
            } else {
                return false;
            }
        }
        out = val;
        return true;
    }

    bool parseString(std::string& out) {
        skipWhitespace();
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    return false;
                }
                char esc = src_[pos_++];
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
                    uint32_t cp = 0;
                    if (!parseHex4(cp)) {
                        return false;
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 2 <= src_.size() &&
                        src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!parseHex4(low)) {
                            return false;
                        }
                        if (low >= 0xDC00 && low <= 0xDFFF) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                    }
                    appendCodePointUtf8(cp, out);
                    break;
                }
                default:
                    return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseNumber(JsonValue& out) {
        size_t start = pos_;
        if (src_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            return false;
        }
        while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                return false;
            }
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                ++pos_;
            }
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                return false;
            }
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                ++pos_;
            }
        }
        try {
            double val = std::stod(src_.substr(start, pos_ - start));
            out.data = val;
            return true;
        } catch (...) {
            return false;
        }
    }

    const std::string& src_;
    size_t pos_ = 0;
};

std::string EscapeJson(const std::string& raw) {
    std::ostringstream oss;
    for (unsigned char c : raw) {
        switch (c) {
        case '"': oss << "\\\""; break;
        case '\\': oss << "\\\\"; break;
        case '\b': oss << "\\b"; break;
        case '\f': oss << "\\f"; break;
        case '\n': oss << "\\n"; break;
        case '\r': oss << "\\r"; break;
        case '\t': oss << "\\t"; break;
        default:
            if (c < 0x20) {
                oss << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c) << std::dec;
            } else {
                oss << static_cast<char>(c);
            }
            break;
        }
    }
    return oss.str();
}

const JsonValue* FindField(const JsonObject& obj, const std::string& key) {
    auto it = obj.find(key);
    return it == obj.end() ? nullptr : &it->second;
}

bool GetBoolField(const JsonObject& obj, const std::string& key, bool defaultValue) {
    if (const auto* val = FindField(obj, key)) {
        if (const auto* b = std::get_if<bool>(&val->data)) {
            return *b;
        }
    }
    return defaultValue;
}

double GetNumberField(const JsonObject& obj, const std::string& key, double defaultValue) {
    if (const auto* val = FindField(obj, key)) {
        if (const auto* n = std::get_if<double>(&val->data)) {
            if (std::isfinite(*n)) {
                return *n;
            }
        }
    }
    return defaultValue;
}

std::string GetStringField(const JsonObject& obj, const std::string& key, const std::string& defaultValue = {}) {
    if (const auto* val = FindField(obj, key)) {
        if (const auto* s = std::get_if<std::string>(&val->data)) {
            return *s;
        }
    }
    return defaultValue;
}

void EnsureParentDirectoryExists(const std::wstring& filePath) {
    size_t slash = filePath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return;
    }
    std::wstring dir = filePath.substr(0, slash);
    for (size_t i = 0; i < dir.size(); ++i) {
        if (dir[i] == L'\\' || dir[i] == L'/') {
            std::wstring sub = dir.substr(0, i);
            if (!sub.empty() && sub.back() != L':') {
                CreateDirectoryW(sub.c_str(), nullptr);
            }
        }
    }
    CreateDirectoryW(dir.c_str(), nullptr);
}

constexpr wchar_t kStartupRunSubkey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kStartupValueName[] = L"AudioStream";

}

ConfigStore::ConfigStore() : filePath_(defaultConfigFilePath()) {}

ConfigStore::ConfigStore(std::wstring filePath) : filePath_(std::move(filePath)) {}

const std::wstring& ConfigStore::filePath() const noexcept {
    return filePath_;
}

std::wstring ConfigStore::defaultConfigFilePath() {
    PWSTR appDataPath = nullptr;
    std::wstring baseDir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appDataPath)) && appDataPath) {
        baseDir = appDataPath;
        CoTaskMemFree(appDataPath);
    } else {
        wchar_t buf[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
        std::wstring exePath(buf, len);
        size_t pos = exePath.find_last_of(L"\\/");
        baseDir = (pos != std::wstring::npos) ? exePath.substr(0, pos) : L".";
    }
    return baseDir + L"\\AudioStream\\config.json";
}

bool ConfigStore::load(AppConfig& outConfig) const {
    outConfig = AppConfig{};

    HANDLE file = CreateFileW(filePath_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    HandleGuard fileGuard(file);

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > (4 * 1024 * 1024)) {
        return false;
    }

    std::string raw(static_cast<size_t>(size.QuadPart), '\0');
    DWORD bytesRead = 0;
    if (!ReadFile(file, &raw[0], static_cast<DWORD>(raw.size()), &bytesRead, nullptr)) {
        return false;
    }
    raw.resize(bytesRead);

    JsonValue root;
    JsonParser parser(raw);
    if (!parser.parse(root)) {
        return false;
    }

    const auto* obj = std::get_if<JsonObject>(&root.data);
    if (!obj) {
        return false;
    }

    outConfig.autoMode = GetBoolField(*obj, "autoMode", true);
    outConfig.launchAtStartup = GetBoolField(*obj, "launchAtStartup", false);
    outConfig.minimizeToTray = GetBoolField(*obj, "minimizeToTray", true);

    if (const auto* devField = FindField(*obj, "devices")) {
        if (const auto* arr = std::get_if<JsonArray>(&devField->data)) {
            for (const auto& elem : *arr) {
                const auto* devObj = std::get_if<JsonObject>(&elem.data);
                if (!devObj) {
                    continue;
                }
                DeviceConfig dc;
                dc.id = Utf8ToWide(GetStringField(*devObj, "id"));
                dc.name = Utf8ToWide(GetStringField(*devObj, "name"));
                if (dc.id.empty() && dc.name.empty()) {
                    continue;
                }
                dc.enabled = GetBoolField(*devObj, "enabled", true);
                dc.excluded = GetBoolField(*devObj, "excluded", false);
                dc.muted = GetBoolField(*devObj, "muted", false);
                dc.volume = static_cast<float>(std::clamp(GetNumberField(*devObj, "volume", 1.0), 0.0, 1.0));
                dc.delayMs = std::clamp(static_cast<int>(std::lround(GetNumberField(*devObj, "delayMs", 0.0))),
                                        kMinDelayMs,
                                        kMaxDelayMs);
                outConfig.devices.push_back(std::move(dc));
            }
        }
    }
    return true;
}

bool ConfigStore::save(const AppConfig& config) const {
    EnsureParentDirectoryExists(filePath_);

    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"autoMode\": " << (config.autoMode ? "true" : "false") << ",\n";
    oss << "  \"launchAtStartup\": " << (config.launchAtStartup ? "true" : "false") << ",\n";
    oss << "  \"minimizeToTray\": " << (config.minimizeToTray ? "true" : "false") << ",\n";
    oss << "  \"devices\": [\n";
    for (size_t i = 0; i < config.devices.size(); ++i) {
        const auto& d = config.devices[i];
        float vol = std::clamp(d.volume, 0.0f, 1.0f);
        int delay = std::clamp(d.delayMs, kMinDelayMs, kMaxDelayMs);
        oss << "    {\n";
        oss << "      \"id\": \"" << EscapeJson(WideToUtf8(d.id)) << "\",\n";
        oss << "      \"name\": \"" << EscapeJson(WideToUtf8(d.name)) << "\",\n";
        oss << "      \"enabled\": " << (d.enabled ? "true" : "false") << ",\n";
        oss << "      \"excluded\": " << (d.excluded ? "true" : "false") << ",\n";
        oss << "      \"muted\": " << (d.muted ? "true" : "false") << ",\n";
        oss << "      \"volume\": " << std::fixed << std::setprecision(3) << vol << ",\n";
        oss << "      \"delayMs\": " << delay << "\n";
        oss << "    }" << (i + 1 < config.devices.size() ? "," : "") << "\n";
    }
    oss << "  ]\n";
    oss << "}\n";

    std::string content = oss.str();
    std::wstring tempPath = filePath_ + L".tmp";

    HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD written = 0;
    BOOL writeOk = WriteFile(file, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    FlushFileBuffers(file);
    CloseHandle(file);

    if (!writeOk || written != content.size()) {
        DeleteFileW(tempPath.c_str());
        return false;
    }

    if (!MoveFileExW(tempPath.c_str(), filePath_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tempPath.c_str());
        return false;
    }
    return true;
}

bool ConfigStore::setLaunchAtStartup(bool enable) {
    HKEY key = nullptr;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, kStartupRunSubkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) {
        return false;
    }

    bool ok = false;
    if (enable) {
        wchar_t exePath[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            std::wstring cmd = L"\"" + std::wstring(exePath, len) + L"\" --minimized";
            DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
            ok = (RegSetValueExW(key, kStartupValueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), bytes) == ERROR_SUCCESS);
        }
    } else {
        LSTATUS del = RegDeleteValueW(key, kStartupValueName);
        ok = (del == ERROR_SUCCESS || del == ERROR_FILE_NOT_FOUND);
    }

    RegCloseKey(key);
    return ok;
}

bool ConfigStore::isLaunchAtStartupEnabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunSubkey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    LSTATUS res = RegQueryValueExW(key, kStartupValueName, nullptr, &type, nullptr, &size);
    RegCloseKey(key);
    return res == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t);
}

}
