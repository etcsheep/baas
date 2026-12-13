#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <string>

struct ModConfig {
    std::wstring iniPath;
    std::wstring logPath;

    // [Settings] - Retain override
    std::atomic<bool>     enabled{true};
    std::atomic<bool>     brokerSide{false};
    std::atomic<uint32_t> liveReloadMs{2000};
    std::atomic<bool>     logToFile{true};
    std::atomic<uint32_t> logFirstMessages{10};

    // [WebSocket] - Built-in RFC 6455 WebSocket-to-TCP MQTT bridge
    bool        wsEnabled     = true;
    std::string wsBindAddress = "127.0.0.1";
    uint16_t    wsPort        = 9001;
    std::string wsTargetHost  = "127.0.0.1";
    uint16_t    wsTargetPort  = 1883;

    std::atomic<uint64_t> lastReloadTick{0};
    std::atomic<bool>     reloading{false};

    void Init(HMODULE selfModule);
    void Reload();
    void MaybeReload();
};

extern ModConfig g_config;

void ModLog(const char* fmt, ...);
