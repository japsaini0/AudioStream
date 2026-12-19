#pragma once

#include "AudioTypes.h"
#include <string>

namespace audiostream {

class ConfigStore {
public:
    ConfigStore();
    explicit ConfigStore(std::wstring filePath);

    const std::wstring& filePath() const noexcept;

    bool load(AppConfig& outConfig) const;
    bool save(const AppConfig& config) const;

    static std::wstring defaultConfigFilePath();
    static bool setLaunchAtStartup(bool enable);
    static bool isLaunchAtStartupEnabled();

private:
    std::wstring filePath_;
};

}
