#include "config.h"

#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <mutex>

ModConfig g_config;

namespace {
    std::mutex g_logMutex;
    bool       g_logInitialized = false;

    std::wstring GetModuleDirectory(HMODULE mod) {
        wchar_t buf[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) {
            return L".";
        }
        std::wstring path(buf, len);
        size_t pos = path.find_last_of(L"\\/");
        if (pos == std::wstring::npos) {
            return L".";
        }
        return path.substr(0, pos);
    }

    std::string ReadIniStringUtf8(const std::wstring& path, const wchar_t* section, const wchar_t* key, const wchar_t* defVal) {
        wchar_t wbuf[256] = {};
        DWORD n = GetPrivateProfileStringW(section, key, defVal, wbuf, 256, path.c_str());
        if (n == 0) {
            return "";
        }
        int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
        if (utf8Len <= 0) {
            return "";
        }
        std::string out(static_cast<size_t>(utf8Len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(n), out.data(), utf8Len, nullptr, nullptr);
        return out;
    }

    void WriteDefaultIniIfMissing(const std::wstring& path) {
        DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            return;
        }
        std::ofstream out(path, std::ios::binary);
        if (!out) {
            return;
        }
        out << "; =============================================================================\r\n"
            << "; ETCSheep BaaS: Broker-as-a-Service (https://github.com/etcsheep/baas)\r\n"
            << "; =============================================================================\r\n"
            << "; [EN]    Place version.dll and baas.ini in your SimRail folder (next to SimRail.exe).\r\n"
            << "; [PL]    Umieść version.dll i baas.ini w folderze SimRail (obok SimRail.exe).\r\n"
            << "; [FR]    Placez version.dll et baas.ini dans le dossier SimRail (à côté de SimRail.exe).\r\n"
            << "; [DE]    Lege version.dll und baas.ini in deinen SimRail-Ordner (neben SimRail.exe).\r\n"
            << "; [CS]    Umístěte version.dll a baas.ini do složky SimRail (vedle SimRail.exe).\r\n"
            << "; [ZH]    请将 version.dll 和 baas.ini 放入 SimRail 安装目录（与 SimRail.exe 同级）。\r\n"
            << "; [SHEEP] Baa! Baaa version.dll baa baas.ini -> SimRail.exe. Meeeeh!\r\n"
            << "\r\n"
            << "[Settings]\r\n"
            << "; --- Enabled ---\r\n"
            << "; [EN]    1 = force MQTT Retain=true on published messages, 0 = disabled (normal behavior)\r\n"
            << "; [PL]    1 = wymuś flagę MQTT Retain=true dla publikowanych wiadomości, 0 = wyłączone (domyślne działanie)\r\n"
            << "; [FR]    1 = forcer MQTT Retain=true sur les messages publiés, 0 = désactivé (comportement normal)\r\n"
            << "; [DE]    1 = MQTT Retain=true für veröffentlichte Nachrichten erzwingen, 0 = deaktiviert (Standardverhalten)\r\n"
            << "; [CS]    1 = vynutit MQTT Retain=true u publikovaných zpráv, 0 = vypnuto (výchozí chování)\r\n"
            << "; [ZH]    1 = 强制已发布的 MQTT 消息启用 Retain=true（保留标志），0 = 禁用（游戏默认行为）\r\n"
            << "; [SHEEP] 1 = BAAA! (baa-baa retain!), 0 = meh... (no baa)\r\n"
            << "Enabled=1\r\n"
            << "\r\n"
            << "; --- BrokerSide ---\r\n"
            << "; [EN]    0 = override SimRail's outgoing telemetry client only (recommended, avoids retaining external input commands)\r\n"
            << ";         1 = also override broker-side dispatch for all messages entering the embedded MQTTnet broker\r\n"
            << "; [PL]    0 = nadpisuj tylko klienta telemetrii SimRail (zalecane, nie zachowuje zewnętrznych komend wejściowych)\r\n"
            << ";         1 = nadpisuj też po stronie brokera dla wszystkich wiadomości trafiających do wbudowanego brokera MQTTnet\r\n"
            << "; [FR]    0 = surcharger uniquement le client de télémétrie SimRail (recommandé, évite de retenir les commandes externes)\r\n"
            << ";         1 = surcharger aussi côté broker pour tous les messages entrant dans le broker MQTTnet intégré\r\n"
            << "; [DE]    0 = nur SimRails ausgehenden Telemetrie-Client überschreiben (empfohlen, behält keine externen Eingabebefehle)\r\n"
            << ";         1 = auch brokerseitig für alle Nachrichten im eingebetteten MQTTnet-Broker überschreiben\r\n"
            << "; [CS]    0 = přepsat pouze odchozí telemetrického klienta SimRailu (doporučeno, neuchovává externí vstupní příkazy)\r\n"
            << ";         1 = přepsat také na straně brokeru pro všechny zprávy procházející vestavěným MQTTnet brokerem\r\n"
            << "; [ZH]    0 = 仅覆盖 SimRail 自身的遥测发布客户端（推荐，避免保留外部发送的控制指令）\r\n"
            << ";         1 = 同时在内置 MQTTnet 代理服务器端覆盖所有经过的消息\r\n"
            << "; [SHEEP] 0 = baa-baa out only (good sheep!), 1 = BAAAAAA ALL THE FLOCK!\r\n"
            << "BrokerSide=0\r\n"
            << "\r\n"
            << "; --- LiveReloadMs ---\r\n"
            << "; [EN]    Re-read Enabled and BrokerSide from this INI every N ms (0 = read only at game startup)\r\n"
            << "; [PL]    Odczytuj ponownie Enabled i BrokerSide z tego pliku INI co N ms (0 = tylko przy starcie gry)\r\n"
            << "; [FR]    Relire Enabled et BrokerSide depuis ce fichier INI toutes les N ms (0 = uniquement au démarrage du jeu)\r\n"
            << "; [DE]    Enabled und BrokerSide alle N ms neu aus dieser INI lesen (0 = nur beim Spielstart lesen)\r\n"
            << "; [CS]    Znovu načítat Enabled a BrokerSide z tohoto INI každých N ms (0 = načíst pouze při spuštění hry)\r\n"
            << "; [ZH]    每隔 N 毫秒重新读取此 INI 中的 Enabled 和 BrokerSide（0 = 仅在游戏启动时读取）\r\n"
            << "; [SHEEP] Baa-baa-baa check grass every N ms (0 = graze once, sleep forever)\r\n"
            << "LiveReloadMs=2000\r\n"
            << "\r\n"
            << "; --- LogToFile ---\r\n"
            << "; [EN]    1 = write diagnostic log to baas.log next to version.dll, 0 = silent\r\n"
            << "; [PL]    1 = zapisuj log diagnostyczny do baas.log obok version.dll, 0 = wyłączone\r\n"
            << "; [FR]    1 = écrire le journal de diagnostic dans baas.log à côté de version.dll, 0 = silencieux\r\n"
            << "; [DE]    1 = Diagnoseprotokoll in baas.log neben version.dll schreiben, 0 = stumm\r\n"
            << "; [CS]    1 = zapisovat diagnostický log do baas.log vedle version.dll, 0 = tichý režim\r\n"
            << "; [ZH]    1 = 将诊断日志写入 version.dll 同级的 baas.log，0 = 静默模式\r\n"
            << "; [SHEEP] 1 = bleat loudly into baas.log, 0 = shhh... quiet sheep\r\n"
            << "LogToFile=1\r\n"
            << "\r\n"
            << "; --- LogFirstMessages ---\r\n"
            << "; [EN]    Log the first N topics whose Retain flag is overridden (0 = do not log individual topics)\r\n"
            << "; [PL]    Zaloguj pierwsze N tematów, którym nadpisano flagę Retain (0 = nie loguj pojedynczych tematów)\r\n"
            << "; [FR]    Journaliser les N premiers sujets dont le drapeau Retain est surchargé (0 = ne pas journaliser les sujets)\r\n"
            << "; [DE]    Die ersten N Topics protokollieren, deren Retain-Flag überschrieben wurde (0 = keine einzelnen Topics)\r\n"
            << "; [CS]    Zalogovat prvních N témat, u kterých byl přepsán příznak Retain (0 = nelogovat jednotlivá témata)\r\n"
            << "; [ZH]    记录前 N 条被覆盖 Retain 标志的主题（0 = 不记录单条主题）\r\n"
            << "; [SHEEP] Count first N sheep jumping the fence (0 = no counting, zzz)\r\n"
            << "LogFirstMessages=10\r\n"
            << "\r\n"
            << "[WebSocket]\r\n"
            << "; --- Enabled ---\r\n"
            << "; [EN]    1 = run built-in RFC 6455 WebSocket-to-TCP MQTT bridge alongside SimRail's TCP broker, 0 = disabled\r\n"
            << "; [PL]    1 = uruchom wbudowany mostek WebSocket-TCP MQTT (RFC 6455) obok brokera TCP SimRail, 0 = wyłączone\r\n"
            << "; [FR]    1 = activer le pont WebSocket-TCP MQTT intégré (RFC 6455) avec le broker TCP SimRail, 0 = désactivé\r\n"
            << "; [DE]    1 = integrierte RFC-6455-WebSocket-zu-TCP-MQTT-Brücke neben SimRails TCP-Broker starten, 0 = deaktiviert\r\n"
            << "; [CS]    1 = spustit vestavěný most WebSocket-TCP MQTT (RFC 6455) vedle TCP brokeru SimRailu, 0 = vypnuto\r\n"
            << "; [ZH]    1 = 在 SimRail TCP 代理旁运行内置 RFC 6455 WebSocket 转 TCP MQTT 桥接，0 = 禁用\r\n"
            << "; [SHEEP] 1 = Baa-WebSocket bridge OPEN! 0 = gate closed, meeeh\r\n"
            << "Enabled=1\r\n"
            << "\r\n"
            << "; --- BindAddress ---\r\n"
            << "; [EN]    Address to listen on: 127.0.0.1 (local only) or 0.0.0.0 (LAN access)\r\n"
            << "; [PL]    Adres nasłuchu: 127.0.0.1 (tylko lokalnie) lub 0.0.0.0 (dostęp z sieci LAN)\r\n"
            << "; [FR]    Adresse d'écoute : 127.0.0.1 (local uniquement) ou 0.0.0.0 (accès réseau local LAN)\r\n"
            << "; [DE]    Lauschadresse: 127.0.0.1 (nur lokal) oder 0.0.0.0 (LAN-Zugriff)\r\n"
            << "; [CS]    Adresa pro naslouchání: 127.0.0.1 (pouze lokálně) nebo 0.0.0.0 (přístup z LAN)\r\n"
            << "; [ZH]    监听地址：127.0.0.1（仅本机访问）或 0.0.0.0（允许局域网访问）\r\n"
            << "; [SHEEP] 127.0.0.1 = own pasture only, 0.0.0.0 = whole meadow baa!\r\n"
            << "BindAddress=127.0.0.1\r\n"
            << "\r\n"
            << "; --- Port ---\r\n"
            << "; [EN]    WebSocket port (clients connect to ws://127.0.0.1:9001 or ws://127.0.0.1:9001/mqtt)\r\n"
            << "; [PL]    Port WebSocket (klienci łączą się z ws://127.0.0.1:9001 lub ws://127.0.0.1:9001/mqtt)\r\n"
            << "; [FR]    Port WebSocket (connexion via ws://127.0.0.1:9001 ou ws://127.0.0.1:9001/mqtt)\r\n"
            << "; [DE]    WebSocket-Port (Clients verbinden sich mit ws://127.0.0.1:9001 oder ws://127.0.0.1:9001/mqtt)\r\n"
            << "; [CS]    Port WebSocket (klienti se připojují na ws://127.0.0.1:9001 nebo ws://127.0.0.1:9001/mqtt)\r\n"
            << "; [ZH]    WebSocket 监听端口（客户端连接 ws://127.0.0.1:9001 或 ws://127.0.0.1:9001/mqtt）\r\n"
            << "; [SHEEP] Baa-gate number! (ws://127.0.0.1:9001/baa)\r\n"
            << "Port=9001\r\n"
            << "\r\n"
            << "; --- TargetHost / TargetPort ---\r\n"
            << "; [EN]    Upstream SimRail embedded MQTT TCP broker address & port\r\n"
            << "; [PL]    Docelowy adres i port wbudowanego brokera MQTT TCP w SimRail\r\n"
            << "; [FR]    Adresse et port du broker MQTT TCP intégré de SimRail\r\n"
            << "; [DE]    Zieladresse und -port des eingebetteten SimRail-MQTT-TCP-Brokers\r\n"
            << "; [CS]    Cílová adresa a port vestavěného MQTT TCP brokeru v SimRailu\r\n"
            << "; [ZH]    上游 SimRail 内置 MQTT TCP 代理的地址和端口\r\n"
            << "; [SHEEP] Where the big shepherd broker lives (baa-baa 127.0.0.1:1883)\r\n"
            << "TargetHost=127.0.0.1\r\n"
            << "TargetPort=1883\r\n";
    }
}

void ModConfig::Init(HMODULE selfModule) {
    std::wstring dir = GetModuleDirectory(selfModule);
    iniPath = dir + L"\\baas.ini";
    logPath = dir + L"\\baas.log";

    WriteDefaultIniIfMissing(iniPath);

    // Startup-only WebSocket settings
    wsEnabled     = GetPrivateProfileIntW(L"WebSocket", L"Enabled", 1, iniPath.c_str()) != 0;
    wsBindAddress = ReadIniStringUtf8(iniPath, L"WebSocket", L"BindAddress", L"127.0.0.1");
    wsPort        = static_cast<uint16_t>(GetPrivateProfileIntW(L"WebSocket", L"Port", 9001, iniPath.c_str()));
    wsTargetHost  = ReadIniStringUtf8(iniPath, L"WebSocket", L"TargetHost", L"127.0.0.1");
    wsTargetPort  = static_cast<uint16_t>(GetPrivateProfileIntW(L"WebSocket", L"TargetPort", 1883, iniPath.c_str()));

    Reload();
}

void ModConfig::Reload() {
    UINT en     = GetPrivateProfileIntW(L"Settings", L"Enabled", 1, iniPath.c_str());
    UINT broker = GetPrivateProfileIntW(L"Settings", L"BrokerSide", 0, iniPath.c_str());
    UINT reload = GetPrivateProfileIntW(L"Settings", L"LiveReloadMs", 2000, iniPath.c_str());
    UINT logEn  = GetPrivateProfileIntW(L"Settings", L"LogToFile", 1, iniPath.c_str());
    UINT logMsg = GetPrivateProfileIntW(L"Settings", L"LogFirstMessages", 10, iniPath.c_str());

    bool prevEn     = enabled.exchange(en != 0, std::memory_order_relaxed);
    bool prevBroker = brokerSide.exchange(broker != 0, std::memory_order_relaxed);
    liveReloadMs.store(reload, std::memory_order_relaxed);
    logToFile.store(logEn != 0, std::memory_order_relaxed);
    logFirstMessages.store(logMsg, std::memory_order_relaxed);
    lastReloadTick.store(GetTickCount64(), std::memory_order_relaxed);

    if (g_logInitialized && (prevEn != (en != 0) || prevBroker != (broker != 0))) {
        ModLog("Config reloaded: Enabled=%d, BrokerSide=%d", en != 0 ? 1 : 0, broker != 0 ? 1 : 0);
    }
}

void ModConfig::MaybeReload() {
    uint32_t interval = liveReloadMs.load(std::memory_order_relaxed);
    if (interval == 0) {
        return;
    }
    uint64_t now  = GetTickCount64();
    uint64_t last = lastReloadTick.load(std::memory_order_relaxed);
    if (now - last < interval) {
        return;
    }
    bool expected = false;
    if (!reloading.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    Reload();
    reloading.store(false, std::memory_order_release);
}

void ModLog(const char* fmt, ...) {
    if (!g_config.logToFile.load(std::memory_order_relaxed) || g_config.logPath.empty()) {
        return;
    }

    char msgBuf[1024] = {};
    va_list args;
    va_start(args, fmt);
    vsnprintf(msgBuf, sizeof(msgBuf), fmt, args);
    va_end(args);

    SYSTEMTIME st = {};
    GetLocalTime(&st);

    std::lock_guard<std::mutex> lock(g_logMutex);
    FILE* f = nullptr;
    const wchar_t* mode = g_logInitialized ? L"ab" : L"wb";
    if (_wfopen_s(&f, g_config.logPath.c_str(), mode) == 0 && f) {
        g_logInitialized = true;
        fprintf(f, "[%02u:%02u:%02u.%03u] %s\r\n",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msgBuf);
        fclose(f);
    }
}
