#pragma once

#include <string>
#include <functional>
#include "../theme.hpp"

namespace ui {

struct AppSettings {
    // Graphics Settings
    bool enableDesktopCapture = true;
    float blurIntensity = 1.0f;
    float glassTintAlpha = 0.75f;
    bool enableSpringAnimations = true;
    bool enableVsync = true;

    // ADB & BlueStacks Settings
    std::string adbPath = "C:\\Program Files\\BlueStacks_nxt\\HD-Adb.exe";
    int adbPort = 5555;
    std::string customDeviceSerial = "127.0.0.1:5555";

    // Il2CppDumper Settings
    std::string dumperExePath = "tools\\Il2CppDumper\\Il2CppDumper.exe";
    std::string outputDir = "dumps";
    bool optForceDump = true;
    bool optGenerateStruct = true;
    bool optGenerateDummyDll = true;

    // Offset Updater Settings
    std::string offsetMappingsPath = "mappings.json";
    std::string offsetFingerprintsPath = "fingerprints.json";
    std::string offsetOutputDir = "offsets_out";
    bool offsetAutoLoadAfterDump = true;
};

class SettingsModal {
public:
    SettingsModal();

    // Render the modal dialog
    void Render(bool& isOpen, AppSettings& settings,
                std::function<void(const std::string&)> onTestAdbConnection);

    void SetAdbTestResult(const std::string& result, bool success);

private:
    char m_adbPathBuf[512] = {0};
    char m_dumperPathBuf[512] = {0};
    char m_outputDirBuf[512] = {0};
    char m_serialBuf[128] = {0};

    char m_offsetMappingsBuf[512] = {0};
    char m_offsetFingerprintsBuf[512] = {0};
    char m_offsetOutputDirBuf[512] = {0};

    std::string m_adbTestStatus;
    bool m_adbTestSuccess = false;
    bool m_wasOpen = false;

    void SyncFromSettings(const AppSettings& s);
    void SyncToSettings(AppSettings& s);
};

} // namespace ui
