#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""End-to-end smoke test client for medpro_bridge --mock (HTTP/REST/SSE, Auth, OSC, UDP Discovery)."""

import argparse
import json
import socket
import struct
import urllib.error
import urllib.request


def osc_pad4(b: bytes) -> bytes:
    """Pad byte buffer up to OSC 4-byte boundary."""
    rem = len(b) & 3
    return b + (b"\x00" * (4 - rem) if rem else b"")


def osc_msg(addr: str, *args) -> bytes:
    """Encode an OSC 1.0 UDP message with int ('i') and str ('s') arguments."""
    out = osc_pad4(addr.encode("ascii") + b"\x00")
    tags = "," + "".join("i" if isinstance(a, int) else "s" for a in args)
    out += osc_pad4(tags.encode("ascii") + b"\x00")
    for a in args:
        if isinstance(a, int):
            out += struct.pack(">i", a)
        else:
            out += osc_pad4(str(a).encode("ascii") + b"\x00")
    return out


def http_req(port: int, path: str, method: str = "GET", body: bytes | None = None, headers: dict | None = None):
    """Send an HTTP/1.1 request and return (status_code, raw_body)."""
    req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=body, method=method)
    for k, v in (headers or {}).items():
        req.add_header(k, v)
    try:
        with urllib.request.urlopen(req, timeout=3.0) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()


def main() -> None:
    """Run all smoke assertions against both open and authenticated mock bridge instances."""
    ap = argparse.ArgumentParser()
    ap.add_argument("--http-port", type=int, required=True)
    ap.add_argument("--osc-port", type=int, required=True)
    ap.add_argument("--osc-prefix", default="/sega")
    ap.add_argument("--discover-port", type=int, required=True)
    ap.add_argument("--auth-http-port", type=int, required=True)
    ap.add_argument("--token", required=True)
    ap.add_argument("--title", default="SEGA // MEGA EVERDRIVE PRO BRIDGE")
    ns = ap.parse_args()

    # 1. Dashboard HTML, Status, and Telemetry REST endpoints
    st, html = http_req(ns.http_port, "/")
    assert st == 200 and b"SEGA // MEGA EVERDRIVE PRO BRIDGE" in html, "dashboard HTML missing"

    st, body = http_req(ns.http_port, "/api/status")
    assert st == 200
    status = json.loads(body.decode("utf-8"))
    assert status["connected"] is True and status["mock"] is True, f"unexpected status: {status}"
    assert status["title"] == ns.title and status["osc_prefix"] == ns.osc_prefix
    assert status["v50"] == 4980 and status["telem"]["fps"] in (30, 60)

    st, tbody = http_req(ns.http_port, "/api/telem")
    assert st == 200 and json.loads(tbody.decode("utf-8"))["fps"] in (30, 60)

    # 2. SSE delivers status + buffered log events on connect
    with urllib.request.urlopen(f"http://127.0.0.1:{ns.http_port}/api/events", timeout=3.0) as sse:
        chunk = sse.read(1024)
        assert b"event: status" in chunk and b"event: log" in chunk, f"SSE missing status/log: {chunk!r}"

    # 3. Remote commands (scene, flag, poke, user, vpad, peek), MBX, Flash & Code Patch
    for payload in [
        {"op": "scene", "scene": 4, "sub": 2},
        {"op": "flag", "bit": 5, "value": 1},
        {"op": "poke", "id": 1, "value": 4321},
        {"op": "user", "id": 3, "a0": 9, "a1": 8, "a2": 7, "a3": 6},
        {"op": "vpad", "mask": 0x0FF0, "ttl": 6, "port": 0},
        {"op": "peek", "addr": "0x06000000"},
    ]:
        st, _ = http_req(
            ns.http_port,
            "/api/cmd",
            "POST",
            json.dumps(payload).encode("utf-8"),
            {"Content-Type": "application/json"},
        )
        assert st == 200, f"cmd {payload} failed: {st}"

    st, body = http_req(ns.http_port, "/api/telem")
    tjson = json.loads(body.decode("utf-8"))
    assert tjson["scene_id"] == 4 and tjson["user"][1] == 4321, f"telem did not reflect commands: {tjson}"

    st, body = http_req(ns.http_port, "/api/mbx", "POST", b'{"value":48879}', {"Content-Type": "application/json"})
    assert st == 200
    st, body = http_req(ns.http_port, "/api/mbx")
    assert st == 200 and json.loads(body.decode("utf-8"))["mbx"] == 48879

    fake_rom = b"SEGA SSF        HOMEBREW 32X    " + (b"\x00" * 4096)
    st, body = http_req(ns.http_port, "/api/flash?name=test.32x&hard=1", "POST", fake_rom)
    assert st == 200 and json.loads(body.decode("utf-8"))["ok"] is True
    st, body = http_req(ns.http_port, "/api/patch-code?name=test.32x&hard=1", "POST", fake_rom[:2048])
    assert st == 200 and json.loads(body.decode("utf-8"))["patch"] is True

    # 4. Token Auth enforcement (Bearer and X-MedPro-Token)
    st, _ = http_req(ns.auth_http_port, "/api/cmd", "POST", b'{"op":"ping"}')
    assert st == 401, f"expected 401 without token, got {st}"
    st, _ = http_req(ns.auth_http_port, "/api/cmd", "POST", b'{"op":"ping"}', {"X-MedPro-Token": ns.token})
    assert st == 200, f"expected 200 with X-MedPro-Token, got {st}"
    st, _ = http_req(ns.auth_http_port, "/api/cmd", "POST", b'{"op":"ping"}', {"Authorization": f"Bearer {ns.token}"})
    assert st == 200, f"expected 200 with Bearer token, got {st}"

    # 5. UDP Discovery beacon
    usock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    usock.settimeout(2.0)
    usock.sendto(b"SEGA_MEDPRO_DISCOVER", ("127.0.0.1", ns.discover_port))
    ddata, _ = usock.recvfrom(1024)
    djson = json.loads(ddata.decode("utf-8"))
    assert djson["service"] == "medpro-bridge"
    assert djson["http_port"] == ns.http_port and djson["osc_port"] == ns.osc_port
    assert djson["osc_prefix"] == ns.osc_prefix
    usock.close()

    # 6. OSC bidirectional subscribe + command -> telemetry bundle reply
    osock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    osock.bind(("127.0.0.1", 0))
    osock.settimeout(2.0)
    osock.sendto(osc_msg(f"{ns.osc_prefix}/subscribe"), ("127.0.0.1", ns.osc_port))
    osock.sendto(osc_msg(f"{ns.osc_prefix}/cmd/ping"), ("127.0.0.1", ns.osc_port))
    pkt, _ = osock.recvfrom(2048)
    assert pkt.startswith(b"#bundle\x00") and f"{ns.osc_prefix}/profile/fps".encode("ascii") in pkt, (
        f"unexpected OSC reply: {pkt[:64]!r}"
    )
    osock.close()

    print("PASS test_smoke")


if __name__ == "__main__":
    main()
