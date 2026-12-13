# ETCSheep BaaS: Broker-as-a-Service

[![Build and Test](https://github.com/etcsheep/baas/actions/workflows/build.yml/badge.svg)](https://github.com/etcsheep/baas/actions/workflows/build.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

A lightweight, native x64 C++ `version.dll` proxy mod for **SimRail** (Unity IL2CPP) that upgrades SimRail's embedded MQTT broker with two capabilities:

1. **MQTT Retain Override (`Retain = true`)** — Forces SimRail's outgoing MQTT telemetry messages (`physics_output_*`, `etcs/*`, `trainset/*`, etc.) to be published with the MQTT `Retain` flag enabled, so newly connected dashboards, ETCS displays, and hardware panels immediately receive the latest train state instead of waiting for every value to change.
2. **Built-in WebSocket-to-TCP MQTT Bridge** — Exposes SimRail's embedded TCP MQTT broker (`127.0.0.1:1883`) over RFC 6455 WebSockets (`ws://127.0.0.1:9001` / `/mqtt`) so browser-based apps (`mqtt.js`, Paho JS, web dashboards, MQTTX) can connect directly with zero external bridge software.

## Highlights

- **Standalone & BepInEx-compatible**: Proxies `version.dll` (not `winhttp.dll`), so it works without any mod loader *and* coexists cleanly with Doorstop / BepInEx / Cinematic Unity Explorer.
- **Zero external runtime dependencies**: Statically linked CRT (`/MT`); imports only built-in Windows libraries (`KERNEL32.dll`, `WS2_32.dll`, `bcrypt.dll`).
- **Update-resilient IL2CPP hooking**: Resolves `MQTTnet` classes, `Retain`/`Topic` field offsets, and method pointers dynamically at runtime via IL2CPP exports — no hardcoded game offsets.
- **Minimal CPU & latency**:
  - One-shot `il2cpp_runtime_invoke` bootstrap removes itself immediately after initialization (zero per-frame overhead).
  - Blocking `accept()` + blocking `WSAPoll(..., -1)` per WebSocket client (**0% CPU when idle**).
  - `TCP_NODELAY`, 64-bit word-at-a-time in-place XOR unmasking, and zero-copy scatter-gather `WSASend` framing.
- **INI-controlled with live reload**: Enable or disable the retain override at runtime by editing `baas.ini` without restarting SimRail.
- **Process-guarded**: Only activates inside `SimRail.exe`; acts as a transparent `version.dll` proxy in `UnityCrashHandler64.exe` and other subprocesses.

---

## Installation

1. Download `ETCSheep-BaaS-win64.zip` from [GitHub Releases](https://github.com/etcsheep/baas/releases) (or build from source below).
2. Extract **`version.dll`** and **`baas.ini`** directly into your SimRail installation folder next to `SimRail.exe`:
   ```text
   C:\Program Files (x86)\Steam\steamapps\common\SimRail\
   ├── SimRail.exe
   ├── version.dll    <-- place here
   └── baas.ini       <-- place here
   ```
   > **Note:** Do **not** place `version.dll` in `SimRail_Data\Plugins` — Windows loads `version.dll` from the folder containing `SimRail.exe`.
3. Enable MQTT in SimRail's in-game settings (*Settings → Controls → External Devices → MQTT*) and start a driving session.
4. *(Optional)* Check `baas.log` (created next to `version.dll`) to verify hooks installed and topics are being retained.

### Uninstalling

Delete `version.dll` (and optionally `baas.ini` and `baas.log`) from your SimRail folder.

---

## Configuration (`baas.ini`)

If `baas.ini` is missing, BaaS generates one with defaults on startup:

```ini
[Settings]
; 1 = force MQTT Retain=true on published messages, 0 = disabled (normal behavior)
Enabled=1

; 0 = override SimRail's outgoing telemetry client only (recommended)
; 1 = also override broker-side dispatch for all messages entering the embedded broker
BrokerSide=0

; Re-read Enabled and BrokerSide from this INI every N ms (0 = read only at game startup)
LiveReloadMs=2000

; 1 = write diagnostic log to baas.log next to version.dll, 0 = silent
LogToFile=1

; Log the first N topics whose Retain flag is overridden (0 = off)
LogFirstMessages=10

[WebSocket]
; 1 = run built-in WebSocket-to-TCP MQTT bridge alongside TCP 1883, 0 = disabled
Enabled=1

; 127.0.0.1 (local machine only) or 0.0.0.0 (allow LAN connections)
BindAddress=127.0.0.1

; WebSocket listen port (ws://127.0.0.1:9001 or ws://127.0.0.1:9001/mqtt)
Port=9001

; Upstream SimRail embedded MQTT TCP broker
TargetHost=127.0.0.1
TargetPort=1883
```

| Section | Key | Default | Description |
| :--- | :--- | :--- | :--- |
| `[Settings]` | `Enabled` | `1` | Master toggle for forcing `Retain = true`. Supports live reload. |
| `[Settings]` | `BrokerSide` | `0` | `0` hooks `MQTTnet.Client.MqttClient.PublishAsync` only (avoids retaining transient external input commands like horn/button presses). `1` also hooks `MQTTnet.Server.MqttClientSessionsManager.DispatchApplicationMessage`. |
| `[Settings]` | `LiveReloadMs` | `2000` | Interval in ms to re-read `Enabled` and `BrokerSide` from disk (`0` = read once at startup). |
| `[Settings]` | `LogToFile` | `1` | Enables writing diagnostics to `baas.log`. |
| `[Settings]` | `LogFirstMessages` | `10` | Logs the first `N` overridden topics to confirm retention is working without spamming disk I/O. |
| `[Settings]` | `TargetProcess` | `SimRail.exe` | *(Optional)* Host executable filter. |
| `[WebSocket]` | `Enabled` | `1` | Starts the RFC 6455 WebSocket bridge (`0` disables it completely with zero sockets/threads). |
| `[WebSocket]` | `BindAddress` | `127.0.0.1` | IPv4 bind address (`0.0.0.0` for LAN access; ensure Windows Firewall allows the port if using LAN). |
| `[WebSocket]` | `Port` | `9001` | Listening port for WebSocket MQTT clients. |
| `[WebSocket]` | `TargetHost` / `TargetPort` | `127.0.0.1` / `1883` | Upstream TCP address of SimRail's embedded MQTT broker. |

---

## Connecting Over WebSockets

SimRail's native TCP broker stays available on `mqtt://127.0.0.1:1883`, while WebSocket clients can connect simultaneously to `ws://127.0.0.1:9001` or `ws://127.0.0.1:9001/mqtt` (subprotocol `mqtt` / `mqttv3.1`).

Example using [`mqtt.js`](https://github.com/mqttjs/MQTT.js):

```js
import mqtt from 'mqtt';

const client = mqtt.connect('ws://127.0.0.1:9001/mqtt', {
  protocolVersion: 4, // MQTT 3.1.1
});

client.on('connect', () => {
  client.subscribe('#'); // Immediately receives all retained SimRail topics
});

client.on('message', (topic, payload, packet) => {
  console.log(topic, { retain: packet.retain, bytes: payload.length });
});
```

---

## How It Works

1. **Proxy Loader (`src/version_exports.asm`, `src/version_proxy.cpp`)**: Exports all 17 `version.dll` functions at their exact System32 ordinals (`@1`–`@17`). On first invocation of any export, a thread-safe lazy initializer loads `%SystemRoot%\System32\version.dll` and forwards all calls via direct x64 `jmp` thunks (no `LoadLibrary` inside `DllMain`).
2. **Safe IL2CPP Bootstrap (`src/mqtt_hook.cpp`)**: Once `GameAssembly.dll` maps into `SimRail.exe`, a one-shot MinHook detour on `il2cpp_runtime_invoke` runs on Unity's own GC-registered VM thread after `il2cpp_init` has completed. It resolves `MqttApplicationMessage.<Retain>k__BackingField`, `<Topic>k__BackingField`, `MQTTnet.Client.MqttClient.PublishAsync`, and `MQTTnet.Server.MqttClientSessionsManager.DispatchApplicationMessage`, then immediately removes the bootstrap hook.
3. **Retain Override**: Each publish detour checks the cached atomic `Enabled` flag (periodically refreshed from `baas.ini`) and sets the `Retain` byte on `MqttApplicationMessage` before jumping to the original trampoline.
4. **WebSocket Bridge (`src/ws_bridge.cpp`)**: A dedicated Winsock2 accept thread spawns a blocking `WSAPoll` bridge per client, performing RFC 6455 HTTP Upgrade (CNG SHA-1 + Base64) and streaming binary frames directly to/from SimRail's local TCP broker.

---

## Building from Source

### Prerequisites
- Windows x64
- Visual Studio 2022 or 2026 with **Desktop development with C++** (MSVC x64 toolset, `ml64`, Windows SDK)
- `git` (used by `build.ps1` to fetch a pinned revision of [MinHook](https://github.com/TsudaKageyu/minhook))
- Python 3 *(optional, for running automated tests)*

### Build & Test

```powershell
# Build x64 version.dll (auto-fetches pinned MinHook if missing)
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean

# Run automated proxy, process guard, and WebSocket bridge tests
python .\tests\test_proxy_and_ws.py .\build\Release\version.dll
```

Output is written to `build\Release\version.dll` and `build\Release\baas.ini`.

---

## GitHub Actions & Releases

The workflow at [.github/workflows/build.yml](.github/workflows/build.yml) automatically:
- Builds x64 `version.dll` on `windows-latest` on every push and pull request.
- Verifies all 17 `version.dll` PE exports and confirms zero dynamic MSVC runtime dependencies.
- Executes `tests/test_proxy_and_ws.py` against the compiled DLL.
- Uploads `ETCSheep-BaaS-win64.zip` as a workflow artifact.
- Publishes a GitHub Release automatically when you push a version tag:

```bash
git tag v1.0.0
git push origin v1.0.0
```

---

## Troubleshooting

- **No `baas.log` is created**: Make sure `version.dll` is in the root `SimRail` folder next to `SimRail.exe` (not in `SimRail_Data\Plugins`) and `LogToFile=1` in `baas.ini`.
- **WebSocket connects then immediately closes**: SimRail's embedded MQTT broker (`127.0.0.1:1883`) starts only when MQTT is enabled in SimRail's settings and a driving session is loaded.
- **Port `9001` already in use**: Change `Port=` under `[WebSocket]` in `baas.ini` and restart SimRail.

## Credits & License

- Licensed under the [MIT License](LICENSE).
- Uses [MinHook](https://github.com/TsudaKageyu/minhook) (BSD-2-Clause) for x64 inline function hooking.
