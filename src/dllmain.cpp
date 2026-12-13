#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "mqtt_hook.h"
#include "version_proxy.h"
#include "ws_bridge.h"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);
        StartMqttRetainMod(hModule);
        break;
    case DLL_PROCESS_DETACH:
        StopWebSocketBridge(lpReserved != nullptr);
        StopMqttRetainMod(lpReserved != nullptr);
        if (lpReserved == nullptr) {
            UnloadRealVersionDll();
        }
        break;
    }
    return TRUE;
}
