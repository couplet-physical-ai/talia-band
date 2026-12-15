#!/usr/bin/env python3
# /// script
# requires-python = ">=3.12"
# dependencies = []
# ///
"""TALIA Band emulator server (`talia-band/0.1`, docs/protocol.md).

Wraps band_model.BandModel (the device state machine) in a loopback-only TCP device
server (127.0.0.1:47800, newline-delimited JSON) plus a loopback HTTP control API
(127.0.0.1:47801) that stands in for the physical button and battery. Synthetic audio
only; stdlib only (codec 20 also needs a C compiler, band_opus.py); nothing leaves 127.0.0.1.
"""
from __future__ import annotations

import argparse
import asyncio
import base64
import json
import logging
import math
import random
import struct
import sys
import time
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent))
import band_model  # noqa: E402
import band_opus  # noqa: E402

HOST = "127.0.0.1"  # fixed: the emulator never binds anything else
DEVICE_PORT = 47800
CONTROL_PORT = 47801
TICK_S = 0.010
CHUNK_MS = 20
SAMPLE_RATE = 16000
CHUNK_SAMPLES = SAMPLE_RATE * CHUNK_MS // 1000   # 320 samples = 640 bytes
CODEC_OPUS = 20
MAX_LINE = band_model.MAX_LINE
MAX_WRITE_BUFFER = 1 << 20
# How far the emulator itself may fall behind real time and still send every chunk (in a burst of up to
# 5 per tick). Its own lateness (the process descheduled on a busy machine, as on CI runners) is not a
# Band behaviour: the Band's microphone keeps sampling, and the firmware's packet queue drops only
# when the radio can't take more (modelled below by the host's write buffer). Beyond this, skip ahead.
MAX_CATCH_UP_S = 2.0

log = logging.getLogger("band-emulator")
INVALID_ENVELOPE = {"type": "response", "accepted": False, "code": "invalid_envelope"}


class VoiceSynth:
    """Deterministic voice-like PCM16 source: 120-220 Hz harmonics, ~4 Hz syllable
    envelope, silent gaps. Phase is continuous across chunks."""

    def __init__(self, seed: int = 1) -> None:
        self.rng = random.Random(seed)
        self.n = 0                  # absolute sample index
        self.phase = 0.0            # fundamental phase, radians
        self.gain = 0.0             # smoothed gain
        self.speaking = True
        self.seg_end = self._seg_len(True)

    def _seg_len(self, speaking: bool) -> int:
        secs = self.rng.uniform(1.2, 2.4) if speaking else self.rng.uniform(0.3, 0.6)
        return int(secs * SAMPLE_RATE)

    def chunk(self) -> bytes:
        samples = []
        for _ in range(CHUNK_SAMPLES):
            if self.n >= self.seg_end:
                self.speaking = not self.speaking
                self.seg_end = self.n + self._seg_len(self.speaking)
            t = self.n / SAMPLE_RATE
            f0 = 170.0 + 35.0 * math.sin(2 * math.pi * 0.35 * t) + 12.0 * math.sin(2 * math.pi * 1.3 * t)
            self.phase = (self.phase + 2 * math.pi * f0 / SAMPLE_RATE) % (2 * math.pi)
            syll = 0.5 + 0.5 * math.sin(2 * math.pi * 4.0 * t)
            target = (0.25 + 0.75 * syll) if self.speaking else 0.0
            self.gain += (target - self.gain) * 0.004
            v = (math.sin(self.phase) + 0.5 * math.sin(2 * self.phase) +
                 0.33 * math.sin(3 * self.phase) + 0.2 * math.sin(4 * self.phase))
            samples.append(int(max(-32768, min(32767, v * self.gain * 6000))))
            self.n += 1
        return struct.pack(f"<{CHUNK_SAMPLES}h", *samples)


class Emulator:
    def __init__(self, device_id: str = "band-3f9a1c", battery: int = 82, audio: bool = True,
                 codec: int = band_model.CODEC) -> None:
        self.device_id = device_id
        self.audio = audio
        self.codec = codec
        self.boot_n = 1
        self.model = band_model.BandModel(device_id=device_id, boot_id="boot-1", battery_pct=battery, codec=codec)
        # codec 20: the firmware's own encoder (band_opus.py), built before anything listens
        self.opus = band_opus.Encoder() if codec == CODEC_OPUS else None
        self.writer: asyncio.StreamWriter | None = None
        self.synth = VoiceSynth()
        self.audio_next: float | None = None
        self.audio_t_ms = 0
        self.audio_anchor = 0
        # Gaps left in this session's chunk_seq, by cause (reported by /state).
        self.gap_chunks_late = 0          # the emulator fell more than MAX_CATCH_UP_S behind
        self.gap_chunks_backpressure = 0  # the host didn't read (write buffer over MAX_WRITE_BUFFER)
        self._last_state = self.model.state
        self._haptics_seen = 0
        self.device_server: asyncio.Server | None = None
        self.control_server: asyncio.Server | None = None
        self.device_port = 0
        self.control_port = 0
        self._ticker: asyncio.Task | None = None

    # ------------------------------------------------------------------ lifecycle
    async def start(self, port: int = DEVICE_PORT, control_port: int = CONTROL_PORT) -> None:
        self.device_server = await asyncio.start_server(self._on_device, HOST, port)
        self.control_server = await asyncio.start_server(self._on_control, HOST, control_port)
        self.device_port = self.device_server.sockets[0].getsockname()[1]
        self.control_port = self.control_server.sockets[0].getsockname()[1]
        self._ticker = asyncio.create_task(self._tick_loop())
        log.info("device %s on %s:%d, control on %s:%d", self.device_id, HOST, self.device_port,
                 HOST, self.control_port)

    async def stop(self) -> None:
        if self._ticker:
            self._ticker.cancel()
        self._close_writer()
        for s in (self.device_server, self.control_server):
            if s:
                s.close()
        for s in (self.device_server, self.control_server):
            if s:
                await s.wait_closed()

    # ------------------------------------------------------------------ output
    def _after(self) -> None:
        """Log state transitions and local haptics, then flush device lines to the host."""
        m = self.model
        if m.state != self._last_state:
            log.info("state %s -> %s (session=%s fault=%s)", self._last_state, m.state,
                     m.session_id, m.fault)
            self._last_state = m.state
        for h in m.haptics[self._haptics_seen:]:
            log.info("haptic %s", h)
        self._haptics_seen = len(m.haptics)
        self._flush()

    def _flush(self) -> None:
        msgs = self.model.drain()
        w = self.writer
        if w is not None:
            for msg in msgs:
                self._write(w, msg)
        if self.model.off:
            self._close_writer()

    @staticmethod
    def _write(w: asyncio.StreamWriter, msg: dict) -> None:
        if w.is_closing():
            return
        w.write((json.dumps(msg, separators=(",", ":")) + "\n").encode("utf-8"))

    def _close_writer(self) -> None:
        w, self.writer = self.writer, None
        if w is not None:
            w.close()

    # ------------------------------------------------------------------ ticker + audio
    async def _tick_loop(self) -> None:
        self._last_tick = time.monotonic()
        while True:
            await asyncio.sleep(TICK_S)
            self._tick(time.monotonic())

    def _tick(self, now: float) -> None:
        """Advance the device clock and send the audio due by `now`. Also called before a control
        request is applied, so audio captured before a button change keeps the stream it was
        captured in (after a stall, the backlog goes out before the press, not relabelled after)."""
        last = getattr(self, "_last_tick", now)
        ms = int((now - last) * 1000)
        if ms > 0:
            self._last_tick = last + ms / 1000
            self.model.advance(ms)
        if self.audio:
            for _ in range(int(MAX_CATCH_UP_S * 1000 / CHUNK_MS / 5) + 1):
                before = self.audio_next
                self._pump_audio(now)
                if self.audio_next is None or self.audio_next == before or self.audio_next > now:
                    break
        self._after()

    def _pump_audio(self, now: float) -> None:
        m = self.model
        w = self.writer
        stream = m.capture_stream()
        if stream is None or w is None:
            self.audio_next = None
            return
        if self.audio_next is None:
            self.audio_next = now + CHUNK_MS / 1000
            self.audio_t_ms = m.t_ms()
            self.audio_anchor = m.time_anchor_ms
            return
        if now - self.audio_next > MAX_CATCH_UP_S:           # fell far behind: skip ahead, leaving a gap
            missed = int((now - self.audio_next) / (CHUNK_MS / 1000))
            self.gap_chunks_late += missed
            log.warning("audio %.2f s late: skipping %d chunks (a gap in chunk_seq)", now - self.audio_next, missed)
            m.skip_chunk_seq(missed)
            self.audio_t_ms += missed * CHUNK_MS
            self.audio_next += missed * CHUNK_MS / 1000
        if m.time_anchor_ms != self.audio_anchor:            # set_time re-based the clock
            self.audio_anchor = m.time_anchor_ms
            self.audio_t_ms = max(0, m.t_ms() - CHUNK_MS)
        sent = 0
        while now >= self.audio_next and sent < 5:
            pcm = self.synth.chunk()
            chunk_seq = m.next_chunk_seq()
            if chunk_seq == 1:
                self.gap_chunks_late = self.gap_chunks_backpressure = 0
            if self.opus is not None:
                if chunk_seq == 1:          # a new session: fresh encoder, as the firmware does
                    self.opus.reset()
                payload = self.opus.encode(pcm)   # one Opus packet per 20 ms chunk, as on BLE (section 5)
            else:
                payload = pcm
            # A host that stops reading loses this chunk, but its chunk_seq is used up, so the loss is a gap
            # (section 5), as the firmware's packet queue drops its oldest packet and skips its packet_index.
            if w.transport.get_write_buffer_size() <= MAX_WRITE_BUFFER:
                self._write(w, {"type": "audio", "stream": stream, "session_id": m.session_id,
                                "chunk_seq": chunk_seq, "codec": m.codec,
                                "sample_rate_hz": SAMPLE_RATE, "t_ms": self.audio_t_ms,
                                "data": base64.b64encode(payload).decode("ascii")})
            else:
                self.gap_chunks_backpressure += 1
            self.audio_t_ms += CHUNK_MS
            self.audio_next += CHUNK_MS / 1000
            sent += 1

    # ------------------------------------------------------------------ device socket
    async def _on_device(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        if self.writer is not None or self.model.off:
            # One host at a time (the active one wins); a powered-off Band accepts nothing.
            writer.close()
            return
        self.writer = writer
        log.info("host connected")
        self.model.connect()
        self._after()
        buf = b""
        discarding = False
        try:
            while True:
                data = await reader.read(4096)
                if not data:
                    break
                buf += data
                while True:
                    i = buf.find(b"\n")
                    if i < 0:
                        if not discarding and len(buf) > MAX_LINE:
                            self._write(writer, INVALID_ENVELOPE)
                            discarding = True
                        if discarding:
                            buf = b""
                        break
                    line, buf = buf[:i], buf[i + 1:]
                    if discarding:
                        discarding = False
                        continue
                    self._host_line(writer, line)
                    if self.writer is not writer:
                        return
        except (ConnectionError, OSError):
            pass
        finally:
            if self.writer is writer:
                self.writer = None
                log.info("host disconnected")
                self.model.drop_link()
                self._after()
            writer.close()

    def _host_line(self, writer: asyncio.StreamWriter, raw: bytes) -> None:
        if len(raw) > MAX_LINE:
            self._write(writer, INVALID_ENVELOPE)
            return
        try:
            text = raw.decode("utf-8")
        except UnicodeDecodeError:
            self._write(writer, INVALID_ENVELOPE)
            return
        self.model.handle_line(text)
        self._after()

    # ------------------------------------------------------------------ control API
    GESTURE_PATHS = {"/press": "press", "/double": "double", "/hold": "hold_start",
                     "/release": "hold_end", "/hold3s": "hold_3s"}

    async def _on_control(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            head = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), 5)
            lines = head.decode("latin-1").split("\r\n")
            method, target, _ = lines[0].split(" ", 2)
            clen = 0
            headers: dict[str, list[str]] = {}
            for h in lines[1:]:
                if not h:
                    continue
                k, _, v = h.partition(":")
                headers.setdefault(k.strip().lower(), []).append(v.strip())
                if k.strip().lower() == "content-length":
                    clen = int(v.strip())
            if 0 < clen <= 4096:
                await asyncio.wait_for(reader.readexactly(clen), 5)
            refused = self.refuse_request(headers)
            status, body = (403, {"ok": False, "error": refused}) if refused else self.route(method, target)
        except (asyncio.TimeoutError, asyncio.IncompleteReadError, asyncio.LimitOverrunError,
                ValueError, ConnectionError):
            status, body = 400, {"ok": False, "error": "bad request"}
        reason = {200: "OK", 400: "Bad Request", 403: "Forbidden", 404: "Not Found",
                  405: "Method Not Allowed"}[status]
        payload = json.dumps(body, separators=(",", ":")).encode()
        try:
            writer.write(f"HTTP/1.1 {status} {reason}\r\nContent-Type: application/json\r\n"
                         f"Content-Length: {len(payload)}\r\nConnection: close\r\n\r\n".encode() + payload)
            await writer.drain()
        except ConnectionError:
            pass
        finally:
            writer.close()

    def refuse_request(self, headers: dict[str, list[str]]) -> str | None:
        """Blocks browsers (CSRF from any web page, DNS rebinding): the control API presses the Band's
        button, so only local non-browser clients (curl, test harnesses, URLSession) may use it.
        A request must carry exactly one Host header naming this listener (127.0.0.1:<port> or
        localhost:<port>) and no Origin header (browsers send Origin on every cross-origin POST)."""
        if "origin" in headers:
            return "requests with an Origin header are refused (browser)"
        hosts = headers.get("host", [])
        port = self.control_port
        allowed = {f"127.0.0.1:{port}", f"localhost:{port}"}
        if port == 80:
            allowed |= {"127.0.0.1", "localhost"}
        if len(hosts) != 1 or hosts[0].lower() not in allowed:
            return f"Host must be 127.0.0.1:{port} or localhost:{port}"
        return None

    def state_dict(self) -> dict:
        m = self.model
        return {"state": m.state, "session_id": m.session_id, "fault": m.fault,
                "capture_active": m.capture, "rec_indicator": m.led_on,
                "connected": m.connected, "connection_id": m.connection_id,
                "boot_id": m.boot_id, "battery_pct": m.battery_pct, "charging": m.charging,
                "off": m.off,
                "audio_gaps": {"late": self.gap_chunks_late, "backpressure": self.gap_chunks_backpressure}}

    def route(self, method: str, target: str) -> tuple[int, dict]:
        url = urlsplit(target)
        path, q = url.path, parse_qs(url.query, keep_blank_values=True)
        gestures, others = self.GESTURE_PATHS, {"/battery", "/drop-link"}
        if path == "/state":
            if method != "GET":
                return 405, {"ok": False, "error": "use GET"}
            return 200, self.state_dict()
        if path not in gestures and path not in others:
            return 404, {"ok": False, "error": "not found"}
        if method != "POST":
            return 405, {"ok": False, "error": "use POST"}
        m = self.model
        self._tick(time.monotonic())      # send the audio captured before this press first
        if path in gestures:
            if m.off:
                if path != "/press":
                    return 200, {"ok": True, "ignored": "device off", **self.state_dict()}
                self._wake()
            else:
                log.info("gesture %s", gestures[path])
                m.gesture(gestures[path])
                self._after()
        elif path == "/battery":
            try:
                raw = q["pct"][-1]
                if not raw.isascii() or not raw.isdigit() or not 0 <= int(raw) <= 100:
                    raise ValueError
                pct = int(raw)
                charging = m.charging
                if "charging" in q:
                    c = q["charging"][-1]
                    if c not in ("true", "false"):
                        raise ValueError
                    charging = c == "true"
            except (KeyError, ValueError):
                return 400, {"ok": False, "error": "need pct=0..100 and optional charging=true|false"}
            log.info("battery %d%% charging=%s", pct, charging)
            m.set_battery(pct, charging)
            self._after()
        else:  # /drop-link
            if self.writer is not None:
                log.info("drop-link requested")
                self._close_writer()
                m.drop_link()
                self._after()
        return 200, {"ok": True, **self.state_dict()}

    def _wake(self) -> None:
        old = self.model
        self.boot_n += 1
        log.info("wake: boot-%d", self.boot_n)
        self.model = band_model.BandModel(device_id=self.device_id, boot_id=f"boot-{self.boot_n}",
                                          battery_pct=old.battery_pct, charging=old.charging, codec=self.codec)
        self.synth = VoiceSynth()
        self.audio_next = None
        self._last_state = self.model.state
        self._haptics_seen = 0


def _port(s: str) -> int:
    v = int(s)
    if not 0 <= v <= 65535:
        raise argparse.ArgumentTypeError("port out of range")
    return v


async def amain(args: argparse.Namespace) -> None:
    emu = Emulator(device_id=args.device_id, battery=args.battery, audio=not args.no_audio, codec=args.codec)
    await emu.start(args.port, args.control_port)
    await asyncio.Event().wait()


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description="TALIA Band emulator (loopback only, 127.0.0.1)")
    p.add_argument("--device-id", default="band-3f9a1c")
    p.add_argument("--battery", type=int, default=82)
    p.add_argument("--port", type=_port, default=DEVICE_PORT, help="device TCP port (127.0.0.1)")
    p.add_argument("--control-port", type=_port, default=CONTROL_PORT, help="control HTTP port (127.0.0.1)")
    p.add_argument("--no-audio", action="store_true")
    p.add_argument("--codec", type=int, choices=band_model.CODECS, default=band_model.CODEC,
                   help="0 = PCM16 (default), 20 = Opus with the firmware's encoder (needs a C compiler)")
    p.add_argument("--log-level", default="INFO", choices=["DEBUG", "INFO", "WARNING", "ERROR"])
    args = p.parse_args(argv)
    if not 0 <= args.battery <= 100:
        p.error("--battery must be 0..100")
    logging.basicConfig(level=args.log_level, stream=sys.stderr,
                        format="%(asctime)s %(levelname)s %(message)s")
    try:
        asyncio.run(amain(args))
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
