"""Automated end-to-end tests for ETCSheep BaaS (version.dll).

Verifies:
1. Non-SimRail.exe process guard (transparent proxy works; mod stays dormant).
2. Transparent forwarding of System32\\version.dll APIs (lazy-init + fast path + forwarded export).
3. Built-in RFC 6455 WebSocket-to-TCP bridge (handshake, Sec-WebSocket-Protocol: mqtt,
   small & 4 KB binary MQTT frames, PING/PONG keepalives, CLOSE, and clean FreeLibrary unload).

Usage:
    python tests/test_proxy_and_ws.py [path/to/version.dll]
"""

import base64
import ctypes
import hashlib
import os
import pathlib
import shutil
import socket
import struct
import sys
import threading
import time


def make_ws_frame(opcode: int, payload: bytes, mask_key: bytes = b"\x37\xfa\x21\x3d") -> bytes:
    b0 = 0x80 | (opcode & 0x0F)
    n = len(payload)
    if n < 126:
        hdr = bytes([b0, 0x80 | n])
    elif n <= 0xFFFF:
        hdr = struct.pack("!BBH", b0, 0x80 | 126, n)
    else:
        hdr = struct.pack("!BBQ", b0, 0x80 | 127, n)
    masked = bytes(payload[i] ^ mask_key[i & 3] for i in range(n))
    return hdr + mask_key + masked


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("Socket closed early")
        buf.extend(chunk)
    return bytes(buf)


def read_ws_frame(sock: socket.socket):
    b0, b1 = recv_exact(sock, 2)
    opcode = b0 & 0x0F
    masked = (b1 & 0x80) != 0
    length = b1 & 0x7F
    if length == 126:
        length = struct.unpack("!H", recv_exact(sock, 2))[0]
    elif length == 127:
        length = struct.unpack("!Q", recv_exact(sock, 8))[0]
    mask = recv_exact(sock, 4) if masked else None
    payload = recv_exact(sock, length)
    if mask:
        payload = bytes(payload[i] ^ mask[i & 3] for i in range(length))
    return opcode, payload


def free_library(dll) -> None:
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.FreeLibrary.argtypes = [ctypes.c_void_p]
    k32.FreeLibrary.restype = ctypes.c_bool
    assert k32.FreeLibrary(dll._handle), "FreeLibrary failed"


def test_process_guard(src_dll: pathlib.Path, work_dir: pathlib.Path) -> None:
    test_dir = work_dir / "guard"
    test_dir.mkdir(parents=True)
    dll_path = test_dir / "version.dll"
    shutil.copy2(src_dll, dll_path)
    (test_dir / "baas.ini").write_text(
        "[Settings]\r\nEnabled=1\r\nLogToFile=1\r\n\r\n[WebSocket]\r\nEnabled=1\r\nPort=19101\r\n",
        encoding="utf-8",
    )

    v = ctypes.WinDLL(str(dll_path))
    try:
        handle = ctypes.c_uint32(0)
        v.GetFileVersionInfoSizeW.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_uint32)]
        v.GetFileVersionInfoSizeW.restype = ctypes.c_uint32
        sz = v.GetFileVersionInfoSizeW(r"C:\Windows\System32\kernel32.dll", ctypes.byref(handle))
        assert sz > 0, f"GetFileVersionInfoSizeW failed: {sz}"

        # Exercise forwarded export VerLanguageNameW
        lang_buf = ctypes.create_unicode_buffer(128)
        v.VerLanguageNameW.argtypes = [ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_uint32]
        v.VerLanguageNameW.restype = ctypes.c_uint32
        assert v.VerLanguageNameW(0x0409, lang_buf, 128) > 0, "VerLanguageNameW failed"

        time.sleep(0.25)
        assert not (test_dir / "baas.log").exists(), (
            "Mod activated in non-SimRail.exe host process!"
        )
    finally:
        free_library(v)

    print("[PASS] Process guard & version.dll proxy forwarding")


def test_websocket_bridge(src_dll: pathlib.Path, work_dir: pathlib.Path) -> None:
    test_dir = work_dir / "ws"
    test_dir.mkdir(parents=True)
    dll_path = test_dir / "version.dll"
    shutil.copy2(src_dll, dll_path)

    # Bind an ephemeral upstream TCP echo server
    stop_srv = threading.Event()
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    tcp_port = srv.getsockname()[1]
    srv.listen(4)
    srv.settimeout(0.5)

    # Pick a free port for the WebSocket bridge
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    probe.bind(("127.0.0.1", 0))
    ws_port = probe.getsockname()[1]
    probe.close()

    (test_dir / "baas.ini").write_text(
        "[Settings]\r\n"
        "TargetProcess=*\r\n"
        "Enabled=0\r\n"
        "LiveReloadMs=0\r\n"
        "LogToFile=1\r\n\r\n"
        "[WebSocket]\r\n"
        "Enabled=1\r\n"
        "BindAddress=127.0.0.1\r\n"
        f"Port={ws_port}\r\n"
        "TargetHost=127.0.0.1\r\n"
        f"TargetPort={tcp_port}\r\n",
        encoding="utf-8",
    )

    def echo_worker(conn):
        with conn:
            while not stop_srv.is_set():
                try:
                    data = conn.recv(65536)
                    if not data:
                        break
                    conn.sendall(data)
                except OSError:
                    break

    def accept_loop():
        while not stop_srv.is_set():
            try:
                c, _ = srv.accept()
                threading.Thread(target=echo_worker, args=(c,), daemon=True).start()
            except socket.timeout:
                continue
            except OSError:
                break

    threading.Thread(target=accept_loop, daemon=True).start()

    v = ctypes.WinDLL(str(dll_path))
    try:
        ws = None
        for _ in range(60):
            try:
                ws = socket.create_connection(("127.0.0.1", ws_port), timeout=2.0)
                break
            except OSError:
                time.sleep(0.05)
        assert ws is not None, f"Could not connect to WebSocket bridge on port {ws_port}"
        ws.settimeout(3.0)

        # RFC 6455 Upgrade handshake
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        expected_accept = base64.b64encode(
            hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")).digest()
        ).decode("ascii")

        req = (
            "GET /mqtt HTTP/1.1\r\n"
            f"Host: 127.0.0.1:{ws_port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n"
            "Sec-WebSocket-Protocol: mqtt, mqttv3.1\r\n\r\n"
        ).encode("ascii")
        ws.sendall(req)

        resp = b""
        while b"\r\n\r\n" not in resp:
            chunk = ws.recv(4096)
            assert chunk, "Handshake closed"
            resp += chunk
        resp_text = resp.decode("ascii")
        assert "101 Switching Protocols" in resp_text, f"Bad handshake: {resp_text}"
        assert f"Sec-WebSocket-Accept: {expected_accept}" in resp_text, f"Accept mismatch: {resp_text}"
        assert "Sec-WebSocket-Protocol: mqtt" in resp_text, f"Protocol mismatch: {resp_text}"

        # Small binary frame (< 126 bytes)
        small = b"\x10\x16\x00\x04MQTT\x04\x02\x00\x3c\x00\x0aSimRailWeb"
        ws.sendall(make_ws_frame(0x2, small))
        op, got = read_ws_frame(ws)
        assert op == 0x2 and got == small, f"Small frame mismatch: op={op}, len={len(got)}"

        # 4 KB binary frame (16-bit extended length + 64-bit XOR unmasking)
        medium = bytes((i * 37 + 13) & 0xFF for i in range(4096))
        ws.sendall(make_ws_frame(0x2, medium, b"\xaa\x55\x11\xee"))
        got_all = bytearray()
        while len(got_all) < len(medium):
            op, chunk = read_ws_frame(ws)
            assert op == 0x2
            got_all.extend(chunk)
        assert bytes(got_all) == medium, "4096-byte payload mismatch"

        # PING -> PONG
        ping = b"simrail-ping"
        ws.sendall(make_ws_frame(0x9, ping))
        op, pong = read_ws_frame(ws)
        assert op == 0xA and pong == ping, f"Ping/Pong failed: op={op}, pong={pong!r}"

        # CLOSE handshake
        ws.sendall(make_ws_frame(0x8, b"\x03\xe8"))
        op, close_payload = read_ws_frame(ws)
        assert op == 0x8 and close_payload == b"\x03\xe8", f"Close failed: op={op}"
        ws.close()
    finally:
        free_library(v)
        stop_srv.set()
        srv.close()

    print("[PASS] RFC 6455 WebSocket-to-TCP bridge end-to-end")


def main() -> None:
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    src_dll = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else repo_root / "build" / "Release" / "version.dll"
    assert src_dll.exists(), f"DLL not found: {src_dll}"

    work_dir = repo_root / "build" / "test_run"
    if work_dir.exists():
        shutil.rmtree(work_dir)
    work_dir.mkdir(parents=True)
    try:
        test_process_guard(src_dll, work_dir)
        test_websocket_bridge(src_dll, work_dir)
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)

    print("ALL TESTS PASSED!")


if __name__ == "__main__":
    main()
