#include "mqtt_hook.h"
#include "config.h"
#include "il2cpp_api.h"
#include "ws_bridge.h"

#include "MinHook.h"

#include <atomic>
#include <cstring>
#include <string>

namespace {
    // Verified x64 signatures from SimRail's MQTTnet.dll (v4.3.1.873):
    // CancellationToken is an 8-byte struct wrapping CancellationTokenSource*, passed as a 64-bit value.
    using ClientPublishAsyncFn = void* (*)(
        void*    __this,
        void*    applicationMessage,
        void*    cancellationToken,
        void*    method
    );

    using ServerDispatchMessageFn = void* (*)(
        void*    __this,
        void*    senderId,
        void*    senderSessionItems,
        void*    applicationMessage,
        void*    cancellationToken,
        void*    method
    );

    using RuntimeInvokeFn = Il2CppApi::fn_runtime_invoke;

    Il2CppApi               g_api;
    HMODULE                 g_gameAssembly        = nullptr;

    RuntimeInvokeFn         g_origRuntimeInvoke   = nullptr;
    ClientPublishAsyncFn    g_origClientPublish   = nullptr;
    ServerDispatchMessageFn g_origServerDispatch  = nullptr;

    void*                   g_resolvedClientPub   = nullptr;
    void*                   g_resolvedServerDisp  = nullptr;
    size_t                  g_retainFieldOffset   = 0;
    size_t                  g_topicFieldOffset    = 0;

    HANDLE                  g_workerThread        = nullptr;
    HANDLE                  g_resolvedEvent       = nullptr;
    std::atomic<bool>       g_bootstrapDone{false};
    std::atomic<bool>       g_stopRequested{false};
    std::atomic<bool>       g_minHookInitialized{false};
    std::atomic<uint32_t>   g_loggedMessageCount{0};

    bool IsTargetHostProcess(HMODULE selfModule) {
        wchar_t exePath[MAX_PATH] = {};
        DWORD exeLen = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (exeLen == 0 || exeLen >= MAX_PATH) {
            return false;
        }
        const wchar_t* exeName = exePath;
        for (const wchar_t* p = exePath; *p; ++p) {
            if (*p == L'\\' || *p == L'/') {
                exeName = p + 1;
            }
        }

        // Never activate inside crash handlers or embedded browser helper subprocesses
        if (_wcsicmp(exeName, L"UnityCrashHandler64.exe") == 0 ||
            _wcsicmp(exeName, L"UnityCrashHandler32.exe") == 0 ||
            _wcsicmp(exeName, L"ZFGameBrowser.exe") == 0) {
            return false;
        }

        // Read optional TargetProcess override from INI next to version.dll (default: SimRail.exe)
        wchar_t dllPath[MAX_PATH] = {};
        DWORD dllLen = GetModuleFileNameW(selfModule, dllPath, MAX_PATH);
        if (dllLen > 0 && dllLen < MAX_PATH) {
            std::wstring iniPath(dllPath, dllLen);
            size_t pos = iniPath.find_last_of(L"\\/");
            iniPath = (pos == std::wstring::npos ? L"." : iniPath.substr(0, pos)) + L"\\baas.ini";

            wchar_t targetProc[128] = {};
            GetPrivateProfileStringW(L"Settings", L"TargetProcess", L"SimRail.exe", targetProc, 128, iniPath.c_str());
            if (wcscmp(targetProc, L"*") == 0) {
                return true;
            }
            return _wcsicmp(exeName, targetProc) == 0;
        }

        return _wcsicmp(exeName, L"SimRail.exe") == 0;
    }

    // Follow 5-byte relative jmp (0xE9 rel32) export thunks so MinHook patches the real prologue
    void* FollowRel32Jmp(void* addr) {
        auto* b = reinterpret_cast<const uint8_t*>(addr);
        if (b && b[0] == 0xE9) {
            int32_t rel = 0;
            std::memcpy(&rel, b + 1, sizeof(rel));
            return reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(addr) + 5 + static_cast<intptr_t>(rel));
        }
        return addr;
    }

    std::string ReadTopicUtf8(void* applicationMessage) {
        if (!applicationMessage || g_topicFieldOffset == 0) {
            return "<unknown>";
        }
        auto* topicStr = *reinterpret_cast<Il2CppStringLayout**>(
            reinterpret_cast<uintptr_t>(applicationMessage) + g_topicFieldOffset
        );
        if (!topicStr || topicStr->length <= 0 || topicStr->length > 512) {
            return "<empty>";
        }
        int utf8Len = WideCharToMultiByte(
            CP_UTF8, 0, topicStr->chars, topicStr->length, nullptr, 0, nullptr, nullptr
        );
        if (utf8Len <= 0) {
            return "<encoding-error>";
        }
        std::string out(static_cast<size_t>(utf8Len), '\0');
        WideCharToMultiByte(
            CP_UTF8, 0, topicStr->chars, topicStr->length, out.data(), utf8Len, nullptr, nullptr
        );
        return out;
    }

    void ApplyRetainOverride(const char* sourceTag, void* applicationMessage) {
        if (!applicationMessage || g_retainFieldOffset == 0) {
            return;
        }
        auto* retainPtr = reinterpret_cast<uint8_t*>(
            reinterpret_cast<uintptr_t>(applicationMessage) + g_retainFieldOffset
        );
        uint8_t prev = *retainPtr;
        *retainPtr = 1;

        uint32_t maxLogs = g_config.logFirstMessages.load(std::memory_order_relaxed);
        if (maxLogs > 0) {
            uint32_t idx = g_loggedMessageCount.fetch_add(1, std::memory_order_relaxed);
            if (idx < maxLogs) {
                std::string topic = ReadTopicUtf8(applicationMessage);
                ModLog("[%s] Forced Retain: %u -> 1 on topic '%s'", sourceTag, prev, topic.c_str());
            }
        }
    }

    void* Hook_ClientPublishAsync(
        void* __this,
        void* applicationMessage,
        void* cancellationToken,
        void* method
    ) {
        g_config.MaybeReload();
        if (g_config.enabled.load(std::memory_order_relaxed)) {
            ApplyRetainOverride("Client.PublishAsync", applicationMessage);
        }
        return g_origClientPublish(__this, applicationMessage, cancellationToken, method);
    }

    void* Hook_ServerDispatchMessage(
        void* __this,
        void* senderId,
        void* senderSessionItems,
        void* applicationMessage,
        void* cancellationToken,
        void* method
    ) {
        g_config.MaybeReload();
        if (g_config.enabled.load(std::memory_order_relaxed) &&
            g_config.brokerSide.load(std::memory_order_relaxed)) {
            ApplyRetainOverride("Server.Dispatch", applicationMessage);
        }
        return g_origServerDispatch(
            __this, senderId, senderSessionItems, applicationMessage, cancellationToken, method
        );
    }

    const Il2CppImage* FindImage(const Il2CppApi& api, const Il2CppDomain* domain, const char* targetName) {
        size_t count = 0;
        const Il2CppAssembly** assemblies = api.domain_get_assemblies(domain, &count);
        if (!assemblies || count == 0) {
            return nullptr;
        }
        size_t targetLen = std::strlen(targetName);
        for (size_t i = 0; i < count; ++i) {
            const Il2CppImage* img = api.assembly_get_image(assemblies[i]);
            if (!img) continue;
            const char* name = api.image_get_name(img);
            if (!name) continue;
            if (_stricmp(name, targetName) == 0) {
                return img;
            }
            if (_strnicmp(name, targetName, targetLen) == 0 && _stricmp(name + targetLen, ".dll") == 0) {
                return img;
            }
        }
        return nullptr;
    }

    FieldInfo* FindFieldByExactOrSubstring(const Il2CppApi& api, Il2CppClass* klass, const char* exactName, const char* fallbackSubstr) {
        FieldInfo* field = api.class_get_field_from_name(klass, exactName);
        if (field) {
            return field;
        }
        void* iter = nullptr;
        while (FieldInfo* f = api.class_get_fields(klass, &iter)) {
            const char* fname = api.field_get_name(f);
            if (fname && std::strstr(fname, fallbackSubstr) != nullptr) {
                return f;
            }
        }
        return nullptr;
    }

    // Runs ONCE on Unity's own GC-registered IL2CPP thread after il2cpp_init has completed.
    // Performs pure metadata resolution and signals the background worker thread to install hooks.
    void* Hook_RuntimeInvoke(const MethodInfo* method, void* obj, void** params, void** exc) {
        if (!g_bootstrapDone.load(std::memory_order_acquire)) {
            if (!g_bootstrapDone.exchange(true, std::memory_order_acq_rel)) {
                Il2CppDomain* domain = g_api.domain_get();
                const Il2CppImage* mqttImage = domain ? FindImage(g_api, domain, "MQTTnet") : nullptr;
                if (mqttImage) {
                    ModLog("Found MQTTnet image on VM thread: %s", g_api.image_get_name(mqttImage));

                    Il2CppClass* msgClass = g_api.class_from_name(mqttImage, "MQTTnet", "MqttApplicationMessage");
                    if (msgClass) {
                        FieldInfo* retainField = FindFieldByExactOrSubstring(g_api, msgClass, "<Retain>k__BackingField", "Retain");
                        if (retainField) {
                            g_retainFieldOffset = g_api.field_get_offset(retainField);
                            ModLog("Resolved MqttApplicationMessage.%s at offset 0x%zX",
                                   g_api.field_get_name(retainField), g_retainFieldOffset);
                        }
                        FieldInfo* topicField = FindFieldByExactOrSubstring(g_api, msgClass, "<Topic>k__BackingField", "Topic");
                        if (topicField) {
                            g_topicFieldOffset = g_api.field_get_offset(topicField);
                            ModLog("Resolved MqttApplicationMessage.%s at offset 0x%zX",
                                   g_api.field_get_name(topicField), g_topicFieldOffset);
                        }
                    }

                    Il2CppClass* clientClass = g_api.class_from_name(mqttImage, "MQTTnet.Client", "MqttClient");
                    if (clientClass) {
                        const MethodInfo* publishMethod = g_api.class_get_method_from_name(clientClass, "PublishAsync", 2);
                        if (publishMethod) {
                            g_resolvedClientPub = reinterpret_cast<const MethodInfoHeader*>(publishMethod)->methodPointer;
                            ModLog("Resolved MQTTnet.Client.MqttClient.PublishAsync -> %p (RVA 0x%zX)",
                                   g_resolvedClientPub,
                                   reinterpret_cast<uintptr_t>(g_resolvedClientPub) - reinterpret_cast<uintptr_t>(g_gameAssembly));
                        }
                    }

                    Il2CppClass* sessionsMgrClass = g_api.class_from_name(mqttImage, "MQTTnet.Server", "MqttClientSessionsManager");
                    if (sessionsMgrClass) {
                        const MethodInfo* dispatchMethod = g_api.class_get_method_from_name(sessionsMgrClass, "DispatchApplicationMessage", 4);
                        if (dispatchMethod) {
                            g_resolvedServerDisp = reinterpret_cast<const MethodInfoHeader*>(dispatchMethod)->methodPointer;
                            ModLog("Resolved MQTTnet.Server.MqttClientSessionsManager.DispatchApplicationMessage -> %p (RVA 0x%zX)",
                                   g_resolvedServerDisp,
                                   reinterpret_cast<uintptr_t>(g_resolvedServerDisp) - reinterpret_cast<uintptr_t>(g_gameAssembly));
                        }
                    }
                } else {
                    ModLog("ERROR: MQTTnet assembly not found on VM thread.");
                }

                if (g_resolvedEvent) {
                    SetEvent(g_resolvedEvent);
                }
            }
        }
        return g_origRuntimeInvoke(method, obj, params, exc);
    }

    // Background worker thread: NEVER calls any il2cpp_* function (avoids Boehm GC unknown-thread crashes).
    DWORD WINAPI HookInitThread(LPVOID param) {
        HMODULE selfModule = static_cast<HMODULE>(param);
        if (!IsTargetHostProcess(selfModule)) {
            return 0;
        }

        g_config.Init(selfModule);

        ModLog("ETCSheep BaaS started (Enabled=%d, BrokerSide=%d, LiveReloadMs=%u, WebSocket=%d)",
               g_config.enabled.load() ? 1 : 0,
               g_config.brokerSide.load() ? 1 : 0,
               g_config.liveReloadMs.load(),
               g_config.wsEnabled ? 1 : 0);

        StartWebSocketBridge();

        if (!g_config.enabled.load() && g_config.liveReloadMs.load() == 0) {
            ModLog("Retain override is disabled in baas.ini and LiveReloadMs=0; skipping IL2CPP hooks.");
            return 0;
        }

        // 1. Wait for GameAssembly.dll to be mapped by UnityPlayer.dll
        HMODULE gameAssembly = nullptr;
        for (int attempt = 0; attempt < 600 && !g_stopRequested.load(); ++attempt) {
            gameAssembly = GetModuleHandleW(L"GameAssembly.dll");
            if (gameAssembly) break;
            Sleep(100);
        }
        if (!gameAssembly || g_stopRequested.load()) {
            ModLog("Timed out or stopped waiting for GameAssembly.dll.");
            return 0;
        }
        g_gameAssembly = gameAssembly;

        if (!g_api.Resolve(gameAssembly)) {
            ModLog("Failed to resolve required il2cpp_* exports from GameAssembly.dll.");
            return 0;
        }

        // 2. Initialize MinHook and hook il2cpp_runtime_invoke as a safe one-shot VM-thread bootstrap
        MH_STATUS st = MH_Initialize();
        if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
            ModLog("ERROR: MH_Initialize failed (%d).", static_cast<int>(st));
            return 0;
        }
        g_minHookInitialized.store(true);

        void* runtimeInvokeTarget = FollowRel32Jmp(reinterpret_cast<void*>(g_api.runtime_invoke));
        g_resolvedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        st = MH_CreateHook(
            runtimeInvokeTarget,
            reinterpret_cast<LPVOID>(&Hook_RuntimeInvoke),
            reinterpret_cast<LPVOID*>(&g_origRuntimeInvoke)
        );
        if (st != MH_OK || MH_EnableHook(runtimeInvokeTarget) != MH_OK) {
            ModLog("ERROR: Failed to install il2cpp_runtime_invoke bootstrap hook (%d).", static_cast<int>(st));
            return 0;
        }
        ModLog("Installed one-shot il2cpp_runtime_invoke bootstrap hook at %p; waiting for Unity VM...", runtimeInvokeTarget);

        // 3. Wait until Unity's VM thread executes Hook_RuntimeInvoke and resolves MQTTnet metadata
        while (!g_stopRequested.load()) {
            DWORD waitRes = WaitForSingleObject(g_resolvedEvent, 200);
            if (waitRes == WAIT_OBJECT_0) {
                break;
            }
        }

        // Remove bootstrap hook immediately so il2cpp_runtime_invoke has zero ongoing overhead
        Sleep(50);
        MH_DisableHook(runtimeInvokeTarget);
        MH_RemoveHook(runtimeInvokeTarget);

        if (g_stopRequested.load()) {
            return 0;
        }

        if (g_retainFieldOffset == 0 || (!g_resolvedClientPub && !g_resolvedServerDisp)) {
            ModLog("ERROR: Could not resolve Retain offset or MQTTnet hook targets.");
            return 0;
        }

        // 4. Install MinHook detours on the resolved MQTTnet publish/dispatch targets
        if (g_resolvedClientPub) {
            st = MH_CreateHook(
                g_resolvedClientPub,
                reinterpret_cast<LPVOID>(&Hook_ClientPublishAsync),
                reinterpret_cast<LPVOID*>(&g_origClientPublish)
            );
            if (st == MH_OK && MH_EnableHook(g_resolvedClientPub) == MH_OK) {
                ModLog("Hook installed: MQTTnet.Client.MqttClient.PublishAsync");
            } else {
                ModLog("WARNING: Failed to hook Client.PublishAsync (%d).", static_cast<int>(st));
            }
        }

        if (g_resolvedServerDisp) {
            st = MH_CreateHook(
                g_resolvedServerDisp,
                reinterpret_cast<LPVOID>(&Hook_ServerDispatchMessage),
                reinterpret_cast<LPVOID*>(&g_origServerDispatch)
            );
            if (st == MH_OK && MH_EnableHook(g_resolvedServerDisp) == MH_OK) {
                ModLog("Hook installed: MQTTnet.Server.MqttClientSessionsManager.DispatchApplicationMessage");
            } else {
                ModLog("WARNING: Failed to hook Server.DispatchApplicationMessage (%d).", static_cast<int>(st));
            }
        }

        ModLog("Initialization complete (bootstrap hook removed).");
        return 0;
    }
}

void StartMqttRetainMod(HMODULE selfModule) {
    g_workerThread = CreateThread(nullptr, 0, HookInitThread, static_cast<LPVOID>(selfModule), 0, nullptr);
}

void StopMqttRetainMod(bool processTerminating) {
    g_stopRequested.store(true);
    if (g_resolvedEvent) {
        SetEvent(g_resolvedEvent);
    }
    if (processTerminating) {
        return;
    }
    if (g_workerThread) {
        WaitForSingleObject(g_workerThread, 3000);
        CloseHandle(g_workerThread);
        g_workerThread = nullptr;
    }
    if (g_resolvedEvent) {
        CloseHandle(g_resolvedEvent);
        g_resolvedEvent = nullptr;
    }
    if (g_minHookInitialized.exchange(false)) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
    }
}
