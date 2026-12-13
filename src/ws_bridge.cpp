#include "ws_bridge.h"
#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
    constexpr size_t kIoBufferSize       = 65536;
    constexpr size_t kMaxHandshakeBytes  = 16384;
    constexpr size_t kMaxFramePayload    = 4 * 1024 * 1024; // 4 MiB safety cap

    std::atomic<bool>   g_wsStop{false};
    std::atomic<bool>   g_wsaStarted{false};
    SOCKET              g_listenSock = INVALID_SOCKET;
    HANDLE              g_acceptThread = nullptr;

    std::mutex          g_clientSocketsMutex;
    std::vector<SOCKET> g_activeSockets;
    std::atomic<int>    g_activeClientThreads{0};

    void TrackSocket(SOCKET s) {
        std::lock_guard<std::mutex> lock(g_clientSocketsMutex);
        g_activeSockets.push_back(s);
    }

    void UntrackSocket(SOCKET s) {
        std::lock_guard<std::mutex> lock(g_clientSocketsMutex);
        auto it = std::find(g_activeSockets.begin(), g_activeSockets.end(), s);
        if (it != g_activeSockets.end()) {
            g_activeSockets.erase(it);
        }
    }

    void SetNoDelay(SOCKET s) {
        BOOL flag = TRUE;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&flag), sizeof(flag));
    }

    bool SendAll(SOCKET s, const uint8_t* data, size_t len) {
        size_t sent = 0;
        while (sent < len) {
            int n = send(s, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
            if (n <= 0) {
                return false;
            }
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    // Zero-copy scatter-gather send of an unmasked RFC 6455 frame (server -> client)
    bool SendWsFrame(SOCKET wsSock, uint8_t opcode, const uint8_t* payload, size_t payloadLen) {
        uint8_t hdr[10] = {};
        size_t hdrLen = 0;
        hdr[0] = static_cast<uint8_t>(0x80u | (opcode & 0x0Fu)); // FIN=1
        if (payloadLen < 126) {
            hdr[1] = static_cast<uint8_t>(payloadLen);
            hdrLen = 2;
        } else if (payloadLen <= 0xFFFF) {
            hdr[1] = 126;
            hdr[2] = static_cast<uint8_t>((payloadLen >> 8) & 0xFF);
            hdr[3] = static_cast<uint8_t>(payloadLen & 0xFF);
            hdrLen = 4;
        } else {
            hdr[1] = 127;
            uint64_t len64 = static_cast<uint64_t>(payloadLen);
            for (int i = 0; i < 8; ++i) {
                hdr[2 + i] = static_cast<uint8_t>((len64 >> (56 - i * 8)) & 0xFF);
            }
            hdrLen = 10;
        }

        if (payloadLen == 0) {
            return SendAll(wsSock, hdr, hdrLen);
        }

        WSABUF bufs[2];
        bufs[0].buf = reinterpret_cast<CHAR*>(hdr);
        bufs[0].len = static_cast<ULONG>(hdrLen);
        bufs[1].buf = reinterpret_cast<CHAR*>(const_cast<uint8_t*>(payload));
        bufs[1].len = static_cast<ULONG>(payloadLen);

        size_t total = hdrLen + payloadLen;
        size_t done  = 0;
        while (done < total) {
            DWORD sent = 0;
            WSABUF cur[2];
            DWORD curCount = 0;
            if (done < hdrLen) {
                cur[0].buf = bufs[0].buf + done;
                cur[0].len = static_cast<ULONG>(hdrLen - done);
                cur[1]     = bufs[1];
                curCount   = 2;
            } else {
                size_t pOff = done - hdrLen;
                cur[0].buf = bufs[1].buf + pOff;
                cur[0].len = static_cast<ULONG>(payloadLen - pOff);
                curCount   = 1;
            }
            int rc = WSASend(wsSock, cur, curCount, &sent, 0, nullptr, nullptr);
            if (rc == SOCKET_ERROR || sent == 0) {
                return false;
            }
            done += sent;
        }
        return true;
    }

    // Fast 64-bit word-at-a-time in-place RFC 6455 XOR unmasking
    void UnmaskInPlace(uint8_t* data, size_t len, const uint8_t mask[4]) {
        uint32_t m32 = 0;
        std::memcpy(&m32, mask, 4);
        uint64_t m64 = (static_cast<uint64_t>(m32) << 32) | static_cast<uint64_t>(m32);

        size_t i = 0;
        for (; i + 8 <= len; i += 8) {
            uint64_t v = 0;
            std::memcpy(&v, data + i, 8);
            v ^= m64;
            std::memcpy(data + i, &v, 8);
        }
        for (; i < len; ++i) {
            data[i] ^= mask[i & 3];
        }
    }

    bool ComputeSha1(const uint8_t* data, size_t len, uint8_t outHash[20]) {
        BCRYPT_ALG_HANDLE hAlg = nullptr;
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA1_ALGORITHM, nullptr, 0))) {
            return false;
        }
        BCRYPT_HASH_HANDLE hHash = nullptr;
        bool ok = false;
        if (BCRYPT_SUCCESS(BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0))) {
            if (BCRYPT_SUCCESS(BCryptHashData(hHash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0)) &&
                BCRYPT_SUCCESS(BCryptFinishHash(hHash, outHash, 20, 0))) {
                ok = true;
            }
            BCryptDestroyHash(hHash);
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return ok;
    }

    std::string Base64Encode(const uint8_t* data, size_t len) {
        static constexpr char kTable[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve(((len + 2) / 3) * 4);
        for (size_t i = 0; i < len; i += 3) {
            uint32_t v = static_cast<uint32_t>(data[i]) << 16;
            if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
            if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);

            out.push_back(kTable[(v >> 18) & 0x3F]);
            out.push_back(kTable[(v >> 12) & 0x3F]);
            out.push_back((i + 1 < len) ? kTable[(v >> 6) & 0x3F] : '=');
            out.push_back((i + 2 < len) ? kTable[v & 0x3F] : '=');
        }
        return out;
    }

    std::string Trim(const std::string& s) {
        size_t a = 0;
        while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
        size_t b = s.size();
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
        return s.substr(a, b - a);
    }

    std::string ToLowerAscii(std::string s) {
        for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    }

    bool ExtractHeader(const std::string& req, const char* headerNameLower, std::string& outVal) {
        size_t pos = req.find("\r\n");
        if (pos == std::string::npos) return false;
        pos += 2;
        while (pos < req.size()) {
            size_t end = req.find("\r\n", pos);
            if (end == std::string::npos || end == pos) break;
            size_t colon = req.find(':', pos);
            if (colon != std::string::npos && colon < end) {
                std::string name = ToLowerAscii(Trim(req.substr(pos, colon - pos)));
                if (name == headerNameLower) {
                    outVal = Trim(req.substr(colon + 1, end - (colon + 1)));
                    return true;
                }
            }
            pos = end + 2;
        }
        return false;
    }

    std::string SelectMqttSubprotocol(const std::string& headerVal) {
        if (headerVal.empty()) return "";
        std::string firstToken;
        size_t pos = 0;
        while (pos < headerVal.size()) {
            size_t comma = headerVal.find(',', pos);
            std::string tok = Trim(headerVal.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos));
            if (!tok.empty()) {
                if (firstToken.empty()) firstToken = tok;
                std::string lower = ToLowerAscii(tok);
                if (lower == "mqtt" || lower == "mqttv3.1" || lower == "mqttv3.1.1") {
                    return tok;
                }
            }
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        return firstToken;
    }

    bool PerformWebSocketHandshake(SOCKET wsSock, std::vector<uint8_t>& leftover) {
        // Bound handshake wait to 5 seconds so idle TCP probes don't linger
        DWORD timeoutMs = 5000;
        setsockopt(wsSock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

        std::string req;
        req.reserve(1024);
        char buf[2048];
        size_t headerEnd = std::string::npos;

        while (req.size() < kMaxHandshakeBytes) {
            int n = recv(wsSock, buf, sizeof(buf), 0);
            if (n <= 0) return false;
            req.append(buf, static_cast<size_t>(n));
            headerEnd = req.find("\r\n\r\n");
            if (headerEnd != std::string::npos) break;
        }
        if (headerEnd == std::string::npos) return false;

        // Clear receive timeout for normal WSAPoll streaming
        timeoutMs = 0;
        setsockopt(wsSock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

        std::string headersOnly = req.substr(0, headerEnd + 2);
        std::string wsKey;
        if (!ExtractHeader(headersOnly, "sec-websocket-key", wsKey) || wsKey.empty()) {
            const char* badReq = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
            SendAll(wsSock, reinterpret_cast<const uint8_t*>(badReq), std::strlen(badReq));
            return false;
        }

        std::string protoHeader;
        std::string selectedProto;
        if (ExtractHeader(headersOnly, "sec-websocket-protocol", protoHeader)) {
            selectedProto = SelectMqttSubprotocol(protoHeader);
        }

        std::string acceptInput = wsKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        uint8_t sha1[20] = {};
        if (!ComputeSha1(reinterpret_cast<const uint8_t*>(acceptInput.data()), acceptInput.size(), sha1)) {
            return false;
        }
        std::string acceptKey = Base64Encode(sha1, 20);

        std::string resp =
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " + acceptKey + "\r\n";
        if (!selectedProto.empty()) {
            resp += "Sec-WebSocket-Protocol: " + selectedProto + "\r\n";
        }
        resp += "\r\n";

        if (!SendAll(wsSock, reinterpret_cast<const uint8_t*>(resp.data()), resp.size())) {
            return false;
        }

        size_t bodyStart = headerEnd + 4;
        if (bodyStart < req.size()) {
            leftover.assign(
                reinterpret_cast<const uint8_t*>(req.data() + bodyStart),
                reinterpret_cast<const uint8_t*>(req.data() + req.size())
            );
        }
        return true;
    }

    SOCKET ConnectUpstreamBroker() {
        addrinfo hints = {};
        hints.ai_family   = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;

        std::string portStr = std::to_string(g_config.wsTargetPort);
        addrinfo* res = nullptr;
        if (getaddrinfo(g_config.wsTargetHost.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
            return INVALID_SOCKET;
        }

        SOCKET tcpSock = INVALID_SOCKET;
        for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
            SOCKET s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (s == INVALID_SOCKET) continue;
            SetNoDelay(s);
            if (connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) {
                tcpSock = s;
                break;
            }
            closesocket(s);
        }
        freeaddrinfo(res);
        return tcpSock;
    }

    // Parses all complete RFC 6455 frames currently in `inBuf`, forwarding data frames to `tcpSock`.
    // Returns false if the connection should close.
    bool ProcessWsInputBuffer(std::vector<uint8_t>& inBuf, SOCKET wsSock, SOCKET tcpSock) {
        size_t pos = 0;
        while (pos + 2 <= inBuf.size()) {
            uint8_t b0 = inBuf[pos];
            uint8_t b1 = inBuf[pos + 1];
            uint8_t opcode = b0 & 0x0Fu;
            bool    masked = (b1 & 0x80u) != 0;
            uint64_t payloadLen = b1 & 0x7Fu;
            size_t headerLen = 2;

            if (payloadLen == 126) {
                if (pos + 4 > inBuf.size()) break;
                payloadLen = (static_cast<uint64_t>(inBuf[pos + 2]) << 8) | inBuf[pos + 3];
                headerLen = 4;
            } else if (payloadLen == 127) {
                if (pos + 10 > inBuf.size()) break;
                payloadLen = 0;
                for (int i = 0; i < 8; ++i) {
                    payloadLen = (payloadLen << 8) | inBuf[pos + 2 + i];
                }
                headerLen = 10;
            }

            if (payloadLen > kMaxFramePayload) {
                SendWsFrame(wsSock, 0x8, nullptr, 0);
                return false;
            }

            size_t maskLen = masked ? 4 : 0;
            size_t frameTotal = headerLen + maskLen + static_cast<size_t>(payloadLen);
            if (pos + frameTotal > inBuf.size()) {
                break; // Wait for more bytes
            }

            uint8_t* payload = inBuf.data() + pos + headerLen + maskLen;
            if (masked) {
                uint8_t mask[4];
                std::memcpy(mask, inBuf.data() + pos + headerLen, 4);
                UnmaskInPlace(payload, static_cast<size_t>(payloadLen), mask);
            }

            switch (opcode) {
            case 0x0: // Continuation
            case 0x1: // Text
            case 0x2: // Binary (standard MQTT-over-WS)
                if (payloadLen > 0) {
                    if (!SendAll(tcpSock, payload, static_cast<size_t>(payloadLen))) {
                        return false;
                    }
                }
                break;
            case 0x8: // Close
                SendWsFrame(wsSock, 0x8, payload, static_cast<size_t>(payloadLen) <= 125 ? static_cast<size_t>(payloadLen) : 0);
                return false;
            case 0x9: // Ping -> reply Pong with same payload
                if (!SendWsFrame(wsSock, 0xA, payload, static_cast<size_t>(payloadLen) <= 125 ? static_cast<size_t>(payloadLen) : 0)) {
                    return false;
                }
                break;
            case 0xA: // Pong
                break;
            default:
                SendWsFrame(wsSock, 0x8, nullptr, 0);
                return false;
            }

            pos += frameTotal;
        }

        if (pos > 0) {
            if (pos == inBuf.size()) {
                inBuf.clear();
            } else {
                size_t rem = inBuf.size() - pos;
                std::memmove(inBuf.data(), inBuf.data() + pos, rem);
                inBuf.resize(rem);
            }
        }
        return true;
    }

    void HandleWsClient(SOCKET wsSock) {
        struct ThreadCounterGuard {
            ThreadCounterGuard()  { g_activeClientThreads.fetch_add(1, std::memory_order_relaxed); }
            ~ThreadCounterGuard() { g_activeClientThreads.fetch_sub(1, std::memory_order_relaxed); }
        } guard;

        SetNoDelay(wsSock);
        TrackSocket(wsSock);

        std::vector<uint8_t> wsInBuf;
        wsInBuf.reserve(kIoBufferSize);

        if (!PerformWebSocketHandshake(wsSock, wsInBuf)) {
            UntrackSocket(wsSock);
            closesocket(wsSock);
            return;
        }

        SOCKET tcpSock = ConnectUpstreamBroker();
        if (tcpSock == INVALID_SOCKET) {
            ModLog("[WebSocket] Upstream MQTT broker %s:%u unreachable; closing WS client.",
                   g_config.wsTargetHost.c_str(), g_config.wsTargetPort);
            SendWsFrame(wsSock, 0x8, nullptr, 0);
            UntrackSocket(wsSock);
            closesocket(wsSock);
            return;
        }
        TrackSocket(tcpSock);

        // Process any frame bytes that arrived coalesced with the HTTP upgrade request
        bool alive = wsInBuf.empty() || ProcessWsInputBuffer(wsInBuf, wsSock, tcpSock);

        std::vector<uint8_t> ioBuf(kIoBufferSize);

        // Zero-CPU blocking WSAPoll loop over the two sockets
        while (alive && !g_wsStop.load(std::memory_order_relaxed)) {
            WSAPOLLFD fds[2] = {};
            fds[0].fd     = wsSock;
            fds[0].events = POLLRDNORM;
            fds[1].fd     = tcpSock;
            fds[1].events = POLLRDNORM;

            int rc = WSAPoll(fds, 2, -1); // Infinite wait: 0% CPU when idle
            if (rc <= 0) {
                break;
            }

            if (fds[0].revents & POLLRDNORM) {
                int n = recv(wsSock, reinterpret_cast<char*>(ioBuf.data()), static_cast<int>(ioBuf.size()), 0);
                if (n <= 0) {
                    break;
                }
                wsInBuf.insert(wsInBuf.end(), ioBuf.data(), ioBuf.data() + n);
                if (!ProcessWsInputBuffer(wsInBuf, wsSock, tcpSock)) {
                    break;
                }
            } else if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                break;
            }

            if (fds[1].revents & POLLRDNORM) {
                int n = recv(tcpSock, reinterpret_cast<char*>(ioBuf.data()), static_cast<int>(ioBuf.size()), 0);
                if (n <= 0) {
                    SendWsFrame(wsSock, 0x8, nullptr, 0);
                    break;
                }
                if (!SendWsFrame(wsSock, 0x2, ioBuf.data(), static_cast<size_t>(n))) {
                    break;
                }
            } else if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                SendWsFrame(wsSock, 0x8, nullptr, 0);
                break;
            }
        }

        UntrackSocket(tcpSock);
        closesocket(tcpSock);
        UntrackSocket(wsSock);
        closesocket(wsSock);
    }

    DWORD WINAPI AcceptLoopThread(LPVOID) {
        WSADATA wsa = {};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            ModLog("[WebSocket] ERROR: WSAStartup failed.");
            return 0;
        }
        g_wsaStarted.store(true);

        addrinfo hints = {};
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        hints.ai_flags    = AI_PASSIVE;

        std::string portStr = std::to_string(g_config.wsPort);
        const char* bindAddr = g_config.wsBindAddress.empty() ? "127.0.0.1" : g_config.wsBindAddress.c_str();

        addrinfo* res = nullptr;
        if (getaddrinfo(bindAddr, portStr.c_str(), &hints, &res) != 0 || !res) {
            ModLog("[WebSocket] ERROR: getaddrinfo failed for %s:%u.", bindAddr, g_config.wsPort);
            return 0;
        }

        SOCKET listenSock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (listenSock == INVALID_SOCKET) {
            freeaddrinfo(res);
            ModLog("[WebSocket] ERROR: socket() failed (%d).", WSAGetLastError());
            return 0;
        }

        BOOL reuse = TRUE;
        setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        if (bind(listenSock, res->ai_addr, static_cast<int>(res->ai_addrlen)) == SOCKET_ERROR ||
            listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
            int err = WSAGetLastError();
            closesocket(listenSock);
            freeaddrinfo(res);
            ModLog("[WebSocket] ERROR: bind/listen failed on %s:%u (WSA error %d).", bindAddr, g_config.wsPort, err);
            return 0;
        }
        freeaddrinfo(res);

        g_listenSock = listenSock;
        ModLog("[WebSocket] Listening on ws://%s:%u -> tcp://%s:%u",
               bindAddr, g_config.wsPort, g_config.wsTargetHost.c_str(), g_config.wsTargetPort);

        while (!g_wsStop.load(std::memory_order_relaxed)) {
            SOCKET clientSock = accept(listenSock, nullptr, nullptr);
            if (clientSock == INVALID_SOCKET) {
                if (g_wsStop.load(std::memory_order_relaxed)) {
                    break;
                }
                Sleep(10);
                continue;
            }
            std::thread(HandleWsClient, clientSock).detach();
        }

        return 0;
    }
}

void StartWebSocketBridge() {
    if (!g_config.wsEnabled) {
        ModLog("[WebSocket] Disabled in baas.ini.");
        return;
    }
    g_wsStop.store(false);
    g_acceptThread = CreateThread(nullptr, 0, AcceptLoopThread, nullptr, 0, nullptr);
}

void StopWebSocketBridge(bool processTerminating) {
    g_wsStop.store(true);

    if (g_listenSock != INVALID_SOCKET) {
        closesocket(g_listenSock);
        g_listenSock = INVALID_SOCKET;
    }

    {
        std::lock_guard<std::mutex> lock(g_clientSocketsMutex);
        for (SOCKET s : g_activeSockets) {
            shutdown(s, SD_BOTH);
        }
    }

    if (processTerminating) {
        return;
    }

    if (g_acceptThread) {
        WaitForSingleObject(g_acceptThread, 3000);
        CloseHandle(g_acceptThread);
        g_acceptThread = nullptr;
    }
    for (int i = 0; i < 200 && g_activeClientThreads.load(std::memory_order_relaxed) > 0; ++i) {
        Sleep(10);
    }
    if (g_wsaStarted.exchange(false)) {
        WSACleanup();
    }
}
