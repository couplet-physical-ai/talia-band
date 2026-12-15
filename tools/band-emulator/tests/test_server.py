"""End-to-end tests for band_emulator over real loopback sockets (stdlib asyncio)."""
from __future__ import annotations

import asyncio
import base64
import json
import sys
from pathlib import Path

import pytest

EMU = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(EMU))
import band_emulator  # noqa: E402

CONSENT = {"recording": True, "talk_back": False, "destination": "transcription-backend",
           "retention": "transcription-backend-default"}


class Host:
    def __init__(self, emu, reader, writer):
        self.emu, self.r, self.w = emu, reader, writer
        self.seq = 1
        self.n = 0
        self.hello = None
        self.backlog = []

    @classmethod
    async def open(cls, emu):
        r, w = await asyncio.open_connection("127.0.0.1", emu.device_port)
        h = cls(emu, r, w)
        h.hello = await h.read()
        return h

    async def read(self, timeout=3.0):
        line = await asyncio.wait_for(self.r.readline(), timeout)
        if not line:
            return None
        return json.loads(line)

    async def read_until(self, pred, timeout=5.0):
        """Next non-matching messages are kept in self.backlog; returns first match."""
        deadline = asyncio.get_running_loop().time() + timeout
        while True:
            msg = await self.read(max(0.05, deadline - asyncio.get_running_loop().time()))
            assert msg is not None, "EOF"
            if pred(msg):
                return msg
            self.backlog.append(msg)

    async def command(self, op, body=None, session=None):
        self.n += 1
        cmd = {"contract": "talia-band/0.1", "device_id": self.hello["device_id"],
               "connection_id": self.hello["connection_id"], "request_id": f"req-{self.n}",
               "seq": self.seq, "session_id": session, "op": op, "body": body or {}}
        self.w.write((json.dumps({"type": "command", "command": cmd}) + "\n").encode())
        await self.w.drain()
        resp = await self.read_until(lambda m: m["type"] == "response")
        if resp["accepted"]:
            self.seq += 1
        return resp

    async def eof(self, timeout=3.0):
        while True:
            msg = await self.read(timeout)
            if msg is None:
                return True

    def close(self):
        self.w.close()


async def http(emu, method, path, headers=None):
    """headers=None sends what curl sends: Host 127.0.0.1:<port>, no Origin."""
    if headers is None:
        headers = [f"Host: 127.0.0.1:{emu.control_port}"]
    r, w = await asyncio.open_connection("127.0.0.1", emu.control_port)
    head = "".join(h + "\r\n" for h in headers)
    w.write(f"{method} {path} HTTP/1.1\r\n{head}Content-Length: 0\r\n\r\n".encode())
    await w.drain()
    raw = await asyncio.wait_for(r.read(), 3)
    w.close()
    head, _, body = raw.partition(b"\r\n\r\n")
    return int(head.split()[1]), json.loads(body)


def run(coro_fn, **emulator_args):
    async def main():
        emu = band_emulator.Emulator(**emulator_args)
        await emu.start(0, 0)
        try:
            await asyncio.wait_for(coro_fn(emu), 12)
        finally:
            await emu.stop()
    asyncio.run(main())


async def start_session(h, sid="sess-1"):
    assert (await h.command("consent", CONSENT, sid))["accepted"]
    assert (await h.command("start", None, sid))["accepted"]
    await h.read_until(lambda m: m["type"] == "event" and m["event"]["state"] == "recording")


def test_binds_loopback_only():
    async def t(emu):
        for s in (emu.device_server, emu.control_server):
            for sock in s.sockets:
                assert sock.getsockname()[0] == "127.0.0.1"
    run(t)


def test_hello_and_status():
    async def t(emu):
        h = await Host.open(emu)
        assert h.hello["type"] == "hello" and h.hello["connection_id"] == "connection-1"
        assert h.hello["boot_id"] == "boot-1" and h.hello["device_id"] == "band-3f9a1c"
        resp = await h.command("status")
        assert resp["accepted"] and resp["event"]["state"] == "idle"
        # bad input
        h.w.write(b"\xff\xfe not utf8\n")
        h.w.write(b"x" * 3000 + b"\n")
        h.w.write(b"{}\n")
        await h.w.drain()
        for _ in range(3):
            assert await h.read_until(lambda m: m["type"] == "response") == {
                "type": "response", "accepted": False, "code": "invalid_envelope"}
        # second host while one is active is closed immediately
        r2, w2 = await asyncio.open_connection("127.0.0.1", emu.device_port)
        assert await asyncio.wait_for(r2.read(), 3) == b""
        w2.close()
        assert (await h.command("status"))["accepted"]
        h.close()
    run(t)


def test_session_audio_ask_flag_and_reconnect():
    async def t(emu):
        h = await Host.open(emu)
        await start_session(h)
        audio = []
        while len(audio) < 5:
            m = await h.read_until(lambda m: m["type"] == "audio")
            audio.append(m)
        for a in audio:
            assert len(base64.b64decode(a["data"])) == 640
            assert a["stream"] == "session" and a["session_id"] == "sess-1"
            assert a["codec"] == 0 and a["sample_rate_hz"] == 16000
        seqs = [a["chunk_seq"] for a in audio]
        assert seqs == sorted(set(seqs)) and seqs[0] >= 1
        ts = [a["t_ms"] for a in audio]
        assert all(b > a for a, b in zip(ts, ts[1:]))
        # ask
        code, body = await http(emu, "POST", "/hold")
        assert code == 200 and body["state"] == "asking"
        a = await h.read_until(lambda m: m["type"] == "audio" and m["stream"] == "ask")
        assert a["chunk_seq"] > seqs[-1]
        code, body = await http(emu, "POST", "/release")
        assert body["state"] == "recording"
        await h.read_until(lambda m: m["type"] == "audio" and m["stream"] == "session")
        # flag
        await http(emu, "POST", "/double")
        flag = await h.read_until(lambda m: m["type"] == "event" and m["event"]["kind"] == "flag")
        assert "t_ms" in flag["event"]
        # state
        code, st = await http(emu, "GET", "/state")
        assert st["capture_active"] and st["rec_indicator"] and st["connected"]
        assert st["session_id"] == "sess-1"
        # drop link
        code, body = await http(emu, "POST", "/drop-link")
        assert code == 200
        assert await h.eof()
        code, st = await http(emu, "GET", "/state")
        assert st["state"] == "fault" and st["fault"] == "connection_lost" and not st["connected"]
        h2 = await Host.open(emu)
        assert h2.hello["connection_id"] == "connection-2"
        h2.n = h.n  # request ids are unique for the whole boot
        resp = await h2.command("status")
        assert resp["event"]["fault"] == "connection_lost" and resp["event"]["state"] == "fault"
        h2.close()
    run(t)


def test_session_audio_opus():
    """--codec 20: hello and snapshots say 20; each audio line carries one 79-byte Opus packet (section 5), with the
    same chunk_seq / stream rules as codec 0, from chunk_seq 1 in every session."""
    async def t(emu):
        h = await Host.open(emu)
        assert h.hello["codec"] == 20
        resp = await h.command("status")
        assert resp["event"]["codec"] == 20
        for sid in ("sess-1", "sess-2"):
            await start_session(h, sid)
            audio = []
            while len(audio) < 4:
                audio.append(await h.read_until(lambda m: m["type"] == "audio"))
            for a in audio:
                pkt = base64.b64decode(a["data"])
                assert len(pkt) == 79 and pkt[0] == 0xB1      # config 22, mono, code 1 (two equal frames)
                assert a["codec"] == 20 and a["sample_rate_hz"] == 16000 and a["session_id"] == sid
            assert [a["chunk_seq"] for a in audio] == list(range(1, 5))
            assert (await h.command("stop", None, sid))["accepted"]
            assert (await h.command("finalized", {"remote": "transcription-backend", "recording_id": f"rec-{sid}"}, sid))["accepted"]
        h.close()
    run(t, codec=20)


def test_battery():
    async def t(emu):
        h = await Host.open(emu)
        code, body = await http(emu, "POST", "/battery?pct=50")
        assert code == 200 and body["battery_pct"] == 50 and not body["charging"]
        assert (await h.command("status"))["event"]["battery_pct"] == 50
        # charging edge reports immediately
        await http(emu, "POST", "/battery?pct=51&charging=true")
        ev = await h.read_until(lambda m: m["type"] == "event" and m["event"]["kind"] == "battery")
        assert ev["event"]["battery_pct"] == 51 and ev["event"]["charging"] is True
        # charging kept when omitted
        code, body = await http(emu, "POST", "/battery?pct=52")
        assert body["charging"] is True
        for bad in ("/battery", "/battery?pct=101", "/battery?pct=-1", "/battery?pct=x",
                    "/battery?pct=5&charging=maybe"):
            assert (await http(emu, "POST", bad))[0] == 400
        h.close()
    run(t)


def test_http_errors():
    async def t(emu):
        assert (await http(emu, "POST", "/nope"))[0] == 404
        assert (await http(emu, "GET", "/press"))[0] == 405
        assert (await http(emu, "POST", "/state"))[0] == 405
    run(t)


def test_hold3s_off_and_wake():
    async def t(emu):
        h = await Host.open(emu)
        await start_session(h)
        code, body = await http(emu, "POST", "/hold3s")
        assert code == 200 and body["off"] and body["state"] == "off"
        assert await h.eof()
        # new connections are refused/closed while off
        try:
            r, w = await asyncio.open_connection("127.0.0.1", emu.device_port)
            assert await asyncio.wait_for(r.read(), 3) == b""
            w.close()
        except ConnectionError:
            pass
        code, st = await http(emu, "GET", "/state")
        assert st["off"] and not st["capture_active"] and not st["rec_indicator"]
        # other gestures are ignored while off
        code, body = await http(emu, "POST", "/double")
        assert code == 200 and body["off"]
        code, body = await http(emu, "POST", "/press")
        assert code == 200 and not body["off"] and body["boot_id"] == "boot-2"
        h2 = await Host.open(emu)
        assert h2.hello["boot_id"] == "boot-2" and h2.hello["connection_id"] == "connection-1"
        h2.close()
    run(t)


def test_control_api_refuses_browsers_and_foreign_hosts():
    async def t(emu):
        p = emu.control_port
        refused = [
            [f"Host: 127.0.0.1:{p}", "Origin: https://evil.example"],     # CSRF from a web page
            [f"Host: localhost:{p}", "Origin: null"],
            [f"host: 127.0.0.1:{p}", "ORIGIN: http://127.0.0.1"],          # header names are case-insensitive
            [f"Host: evil.example:{p}"],                                   # DNS rebinding
            [f"Host: 127.0.0.1:{p + 1}"],
            ["Host: 127.0.0.1"],
            [f"Host: 127.0.0.1:{p}", f"Host: evil.example:{p}"],          # duplicate Host
            [],                                                            # no Host
        ]
        for hdrs in refused:
            for method, path in (("POST", "/press"), ("GET", "/state"), ("POST", "/drop-link")):
                status, body = await http(emu, method, path, hdrs)
                assert status == 403 and body["ok"] is False, (hdrs, method, path)
        assert emu.model.state == "idle"   # nothing was pressed
        # what curl, URLSession and the smoke scripts send still works
        for hdrs in ([f"Host: 127.0.0.1:{p}"], [f"Host: localhost:{p}"], [f"host: LOCALHOST:{p}"]):
            status, body = await http(emu, "GET", "/state", hdrs)
            assert status == 200 and body["state"] == "idle", hdrs
        status, body = await http(emu, "POST", "/press")
        assert status == 200 and body["state"] == "armed"
    run(t)


def test_control_api_with_curl():
    import shutil
    import subprocess
    curl = shutil.which("curl")
    if curl is None:
        import pytest
        pytest.skip("curl not installed")

    async def t(emu):
        base = f"http://127.0.0.1:{emu.control_port}"

        def go(*args):
            return subprocess.run([curl, "-s", "-o", "/dev/null", "-w", "%{http_code}", *args],
                                  capture_output=True, text=True, timeout=5).stdout

        loop = asyncio.get_running_loop()
        assert await loop.run_in_executor(None, go, "-X", "POST", f"{base}/press") == "200"
        assert await loop.run_in_executor(None, go, f"{base}/state") == "200"
        assert await loop.run_in_executor(None, go, "-H", "Origin: https://evil.example",
                                          "-X", "POST", f"{base}/press") == "403"
        assert await loop.run_in_executor(None, go, "-H", "Host: evil.example",
                                          "-X", "POST", f"{base}/press") == "403"
        assert emu.model.state == "armed"
    run(t)


class _StubTransport:
    def __init__(self):
        self.buffered = 0

    def get_write_buffer_size(self):
        return self.buffered


class _StubWriter:
    """Collects audio lines; `transport.buffered` stands in for a host that stopped reading."""

    def __init__(self):
        self.transport = _StubTransport()
        self.lines = []

    def is_closing(self):
        return False

    def write(self, data):
        self.lines.append(json.loads(data))


def _recording_emulator(codec):
    emu = band_emulator.Emulator(codec=codec)
    m = emu.model
    m.connect()
    for n, (op, body, sid) in enumerate([("consent", CONSENT, "sess-1"), ("start", {}, "sess-1")], start=1):
        m.handle_line(json.dumps({"type": "command", "command": {
            "contract": "talia-band/0.1", "device_id": m.device_id, "connection_id": m.connection_id,
            "request_id": f"req-{n}", "seq": n, "session_id": sid, "op": op, "body": body}}))
    m.advance(100)
    assert m.capture_stream() == "session"
    m.drain()
    w = _StubWriter()
    emu.writer = w
    return emu, w


@pytest.mark.parametrize("codec", [0, 20])
def test_lost_audio_is_a_chunk_seq_gap(codec):
    """Audio the host never gets (it stopped reading, or the emulator stalled) still uses up chunk_seq and t_ms,
    so the host sees a gap, never silently shifted audio (protocol section 5)."""
    emu, w = _recording_emulator(codec)
    clock = {"t": 1000.0}

    def step(seconds):                       # wall clock and device clock move together, as in _tick_loop
        clock["t"] += seconds
        emu.model.advance(round(seconds * 1000))
        emu._pump_audio(clock["t"])

    emu._pump_audio(clock["t"])              # starts the audio clock
    for _ in range(3):
        step(0.020)
    assert [a["chunk_seq"] for a in w.lines] == [1, 2, 3]
    w.transport.buffered = band_emulator.MAX_WRITE_BUFFER + 1   # the host stops reading
    for _ in range(2):
        step(0.020)
    w.transport.buffered = 0
    step(0.020)
    assert [a["chunk_seq"] for a in w.lines] == [1, 2, 3, 6]
    assert w.lines[-1]["t_ms"] - w.lines[2]["t_ms"] == 3 * band_emulator.CHUNK_MS
    step(band_emulator.MAX_CATCH_UP_S + 1.0)  # a stall beyond the catch-up window: skip ahead, leaving a gap
    step(0.020)
    pairs = list(zip(w.lines, w.lines[1:]))
    assert max(b["chunk_seq"] - a["chunk_seq"] for a, b in pairs) > 140
    assert emu.state_dict()["audio_gaps"]["late"] > 140 and emu.state_dict()["audio_gaps"]["backpressure"] == 2
    # every gap in chunk_seq is the same gap in t_ms: the audio after a gap is never shifted in time
    assert all(b["t_ms"] - a["t_ms"] == (b["chunk_seq"] - a["chunk_seq"]) * band_emulator.CHUNK_MS for a, b in pairs)
    assert all(a["codec"] == codec for a in w.lines)
