"""TALIA Band device model for `talia-band/0.1` (docs/protocol.md).

This is the emulator's state machine. It mirrors firmware/band/core/band_device.c and
band_proto.c rule for rule, and both replay protocol/fixtures/*.jsonl. It does no I/O:
inputs are host lines and local stimuli, outputs are appended to ``self.out`` as dicts.

Time is a virtual millisecond clock owned by the caller (``now_ms``). ``advance`` steps
it in 10 ms ticks, exactly like the firmware tick, so timers fire in the same order.
Synthetic only: no microphone, no real audio, no network.
"""
from __future__ import annotations

import json
import re

CONTRACT = "talia-band/0.1"
MODEL = "TALIA Band"
FIRMWARE = "0.1.0"
HARDWARE = "xiao-nrf52840-sense"
CODEC = 0                    # default; the emulator can run codec 20 (Opus), the fixtures are codec 0
CODECS = (0, 20)
REVISION = {"firmware": FIRMWARE, "hardware": HARDWARE, "upstream": "transcription-backend-device-routes"}
CAPABILITIES = {"recording": True, "talk_back": False, "full_duplex": False,
                "offline_buffer": False, "flag": True, "ask": True}

TICK_MS = 10
ARM_TIMEOUT_MS = 30_000
BATTERY_MIN_INTERVAL_MS = 60_000
MAX_REQUESTS = 1024
MAX_SESSIONS = 128
MAX_LINE = 1024
MAX_JSON_DEPTH = 32          # nesting deeper than this is invalid_envelope (firmware parser bound)
MAX_UNIX_MS = 2**53 - 1

FIELDS = frozenset({"contract", "device_id", "connection_id", "request_id", "seq",
                    "session_id", "op", "body"})
OPS = frozenset({"status", "consent", "start", "stop", "finalized", "set_time", "haptic"})
SHARED_UNSUPPORTED = frozenset({"playback"})  # in the shared envelope, not on the Band
HAPTIC_PATTERNS = frozenset({"ack", "double", "error", "answer_ready"})
GESTURES = ("press", "double", "hold_start", "hold_end", "hold_3s")

ID_RE = re.compile(r"[a-z][a-z0-9-]{0,63}\Z")
RECORDING_ID_RE = re.compile(r"[A-Za-z0-9._:-]{1,128}\Z")

CONSENT_FROM = frozenset({"idle", "armed", "stopped"})
STOP_FROM = frozenset({"consented", "connecting", "recording", "asking", "fault", "stopping"})
LOCAL_STOP_FROM = frozenset({"consented", "connecting", "recording", "asking"})


class Deny(Exception):
    """A bounded denial code. Never carries input text."""


def _req(cond: bool, code: str) -> None:
    if not cond:
        raise Deny(code)


def _is_id(v) -> bool:
    return type(v) is str and ID_RE.fullmatch(v) is not None


def _no_dupes(pairs):
    keys = [k for k, _ in pairs]
    if len(keys) != len(set(keys)):
        raise Deny("invalid_envelope")
    return dict(pairs)


def _no_constant(_name):
    raise Deny("invalid_envelope")   # NaN / Infinity are not JSON


def parse_host_line(line: str):
    """Strict parse of one host line: {"type":"command","command":{...}}. Raises Deny."""
    if len(line.encode("utf-8")) > MAX_LINE:
        raise Deny("invalid_envelope")
    try:
        outer = json.loads(line, object_pairs_hook=_no_dupes, parse_constant=_no_constant)
    except Deny:
        raise
    except (ValueError, RecursionError):
        raise Deny("invalid_envelope") from None
    _req(_depth(outer) <= MAX_JSON_DEPTH, "invalid_envelope")
    _req(type(outer) is dict and set(outer) == {"type", "command"} and
         outer["type"] == "command", "invalid_envelope")
    return outer["command"]


def _depth(v) -> int:
    if type(v) is dict:
        return 1 + max((_depth(x) for x in v.values()), default=0)
    if type(v) is list:
        return 1 + max((_depth(x) for x in v), default=0)
    return 0


class BandModel:
    def __init__(self, device_id: str = "band-3f9a1c", boot_id: str = "boot-1",
                 battery_pct: int = 82, charging: bool = False, now_ms: int = 0, codec: int = CODEC):
        if codec not in CODECS:
            raise ValueError(f"codec must be one of {CODECS}")
        self.device_id = device_id
        self.codec = codec          # fixed per boot, like the firmware (hello, every snapshot)
        self.boot_id = boot_id
        self.now_ms = now_ms
        self.out: list[dict] = []
        # link
        self.connected = False
        self.generation = 0
        self.connection_id: str | None = None
        self.next_seq = 1
        # replay history (whole boot, survives reconnect)
        self.seen_requests: set[str] = set()
        self.seen_sessions: set[str] = set()
        self.event_seq = 0
        # session state
        self.state = "idle"
        self.session_id: str | None = None
        self.fault: str | None = None
        self.start_attempted = False
        self.remote_finalized = True
        self.pending_start: str | None = None
        self.armed_at: int | None = None
        self.chunk_seq = 0
        # capture gate model (firmware: vendored sk_rec)
        self.capture = False
        self.led_on = False
        self.led_ok = True          # False = the REC LED pad cannot be driven high / read back
        self.mic_ok = True
        # time base
        self.time_anchor_ms = 0     # device ms at set_time (0 = boot until set_time)
        self.unix_ms_at_anchor: int | None = None
        # battery
        self.battery_pct = battery_pct
        self.charging = charging
        self.reported_pct = battery_pct
        self.reported_charging = charging
        self.battery_emit_ms = now_ms
        # power
        self.off = False
        self.haptics: list[str] = []   # patterns played (local log only)

    # ------------------------------------------------------------------ output
    def _emit(self, msg: dict) -> None:
        if self.connected:
            self.out.append(msg)

    def drain(self) -> list[dict]:
        out, self.out = self.out, []
        return out

    def hello(self) -> dict:
        return {"type": "hello", "contract": CONTRACT, "model": MODEL,
                "device_id": self.device_id, "boot_id": self.boot_id,
                "connection_id": self.connection_id, "firmware": FIRMWARE,
                "hardware": HARDWARE, "codec": self.codec, "battery_pct": self.battery_pct}

    def _snapshot(self, kind: str, request_id: str | None, extra: dict | None = None) -> dict:
        self.event_seq += 1
        assert not self.capture or self.led_on, "capture_active without rec_indicator"
        ev = {"contract": CONTRACT, "device_id": self.device_id, "boot_id": self.boot_id,
              "connection_id": self.connection_id, "event_seq": self.event_seq,
              "request_id": request_id, "kind": kind, "state": self.state,
              "session_id": self.session_id, "fault": self.fault,
              "capture_active": self.capture, "rec_indicator": self.led_on,
              "playback_active": False, "local_stop_confirmed": not self.capture,
              "remote_finalized": self.remote_finalized, "battery_pct": self.battery_pct,
              "charging": self.charging, "codec": self.codec, "revision": dict(REVISION),
              "capabilities": dict(CAPABILITIES)}
        if extra:
            ev.update(extra)
        return ev

    def _event(self, kind: str = "state", request_id: str | None = None,
               extra: dict | None = None) -> None:
        if self.connected:
            self.out.append({"type": "event", "event": self._snapshot(kind, request_id, extra)})

    def t_ms(self) -> int:
        return self.now_ms - self.time_anchor_ms

    # ------------------------------------------------------------------ capture gate
    def _capture_start(self) -> str | None:
        """LED on and confirmed, then mic. Returns a fault code or None."""
        if not self.led_ok:
            self.led_on = False
            return "indicator_unavailable"
        self.led_on = True
        if not self.mic_ok:
            self.led_on = False
            return "mic_unavailable"
        self.capture = True
        return None

    def _capture_stop(self) -> None:
        self.capture = False
        self.led_on = False

    def _fault(self, code: str, request_id: str | None = None) -> None:
        self._capture_stop()
        self.state = "fault"
        self.fault = code
        self.pending_start = None
        self.armed_at = None
        self.haptics.append("error")
        self._event("state", request_id)

    # ------------------------------------------------------------------ link
    def connect(self) -> None:
        if self.off or self.connected:
            return
        self.generation += 1
        self.connection_id = f"connection-{self.generation}"
        self.next_seq = 1
        self.connected = True
        self.reported_pct, self.reported_charging = self.battery_pct, self.charging
        self.battery_emit_ms = self.now_ms
        self._emit(self.hello())

    def drop_link(self) -> None:
        if not self.connected:
            return
        self.connected = False
        if self.state == "armed":
            self.state, self.armed_at = "idle", None
        elif self.state not in {"idle", "stopped", "off"}:
            self._fault("connection_lost")

    # ------------------------------------------------------------------ host commands
    def handle_line(self, line: str) -> None:
        if not line.strip(" \t\r\n"):
            return            # blank lines (e.g. a stray CRLF) are ignored: no response
        try:
            cmd = parse_host_line(line)
        except Deny as d:
            self._emit({"type": "response", "accepted": False, "code": str(d)})
            return
        self.handle_command(cmd)

    def handle_command(self, cmd) -> None:
        if not self.connected:
            return
        try:
            op, body, session = self._validate(cmd)
            self._dispatch(op, body, session, cmd["request_id"])
        except Deny as d:
            self._emit({"type": "response", "accepted": False, "code": str(d)})
            return
        rid = cmd["request_id"]
        self.seen_requests.add(rid)
        self.next_seq += 1
        self._emit({"type": "response", "request_id": rid, "accepted": True,
                    "event": self._snapshot("state", rid)})
        self._service()

    def _validate(self, cmd):
        _req(type(cmd) is dict and set(cmd) == FIELDS, "invalid_envelope")
        _req(cmd["contract"] == CONTRACT and type(cmd["contract"]) is str, "incompatible_contract")
        _req(type(cmd["device_id"]) is str and cmd["device_id"] == self.device_id, "wrong_device")
        _req(type(cmd["connection_id"]) is str and cmd["connection_id"] == self.connection_id,
             "stale_connection")
        _req(_is_id(cmd["request_id"]), "invalid_id")
        _req(cmd["request_id"] not in self.seen_requests, "replayed_request")
        _req(type(cmd["seq"]) is int and cmd["seq"] == self.next_seq, "stale_sequence")
        session = cmd["session_id"]
        _req(session is None or _is_id(session), "invalid_id")
        op, body = cmd["op"], cmd["body"]
        _req(not (type(op) is str and op in SHARED_UNSUPPORTED), "unsupported")
        _req(type(op) is str and op in OPS, "unsupported_operation")
        reserve_stop = op in {"consent", "start"} or self.state not in {"idle", "stopped"}
        limit = MAX_REQUESTS - (1 if reserve_stop and op != "stop" else 0)
        _req(len(self.seen_requests) < limit, "history_full")
        _req(type(body) is dict, "invalid_body")
        if op == "consent":
            _req(set(body) == {"recording", "talk_back", "destination", "retention"}, "invalid_body")
            _req(body["recording"] is True, "consent_required")
            _req(type(body["talk_back"]) is bool, "invalid_body")
            _req(body["talk_back"] is False, "unsupported")
            _req(body["destination"] == "transcription-backend" and body["retention"] == "transcription-backend-default",
                 "invalid_body")
        elif op == "finalized":
            _req(set(body) == {"remote", "recording_id"}, "invalid_body")
            _req(body["remote"] == "transcription-backend", "invalid_body")
            _req(type(body["recording_id"]) is str and
                 RECORDING_ID_RE.fullmatch(body["recording_id"]) is not None, "invalid_body")
        elif op == "set_time":
            _req(set(body) == {"unix_ms"}, "invalid_body")
            v = body["unix_ms"]
            _req(type(v) is int and 0 < v <= MAX_UNIX_MS, "invalid_body")
        elif op == "haptic":
            _req(set(body) == {"pattern"}, "invalid_body")
            _req(type(body["pattern"]) is str and body["pattern"] in HAPTIC_PATTERNS, "invalid_body")
        else:
            _req(not body, "invalid_body")
        return op, body, session

    def _dispatch(self, op: str, body: dict, session, request_id: str) -> None:
        # Every check comes before the first mutation in each branch.
        if op in {"status", "set_time", "haptic"}:
            _req(session is None, "stale_session")
            if op == "set_time":
                self.time_anchor_ms = self.now_ms
                self.unix_ms_at_anchor = body["unix_ms"]
            elif op == "haptic":
                self.haptics.append(body["pattern"])
            return
        if op == "consent":
            _req(session is not None, "invalid_id")
            _req(self.state in CONSENT_FROM, "invalid_state")
            _req(session not in self.seen_sessions, "replayed_session")
            _req(len(self.seen_sessions) < MAX_SESSIONS, "history_full")
            self.seen_sessions.add(session)
            self.session_id = session
            self.chunk_seq = 0
            self.start_attempted = False
            self.remote_finalized = True
            self.state = "consented"
            self.fault = None
            self.armed_at = None
            return
        _req(session is not None and session == self.session_id, "stale_session")
        if op == "start":
            _req(self.state == "consented", "consent_required")
            self.state = "connecting"
            self.start_attempted = True
            self.remote_finalized = False
            self.pending_start = request_id
        elif op == "stop":
            _req(self.state in STOP_FROM, "invalid_state")
            self._capture_stop()
            self.pending_start = None
            if self.start_attempted:
                self.state = "stopping"
            else:
                self.state = "stopped"
                self.remote_finalized = True
                self.fault = None
        elif op == "finalized":
            _req(self.state == "stopping" and not self.capture, "invalid_state")
            self.state = "stopped"
            self.remote_finalized = True
            self.fault = None

    # ------------------------------------------------------------------ local stimuli
    def gesture(self, g: str) -> None:
        if self.off:
            return
        assert g in GESTURES, g
        after = None
        if g == "press":
            if self.state in {"idle", "stopped"}:
                self.state, self.armed_at = "armed", self.now_ms
                self.haptics.append("ack")
            elif self.state == "armed":
                self.armed_at = self.now_ms
            elif self.state in LOCAL_STOP_FROM:
                self._capture_stop()
                self.pending_start = None
                if self.start_attempted:
                    self.state = "stopping"
                else:
                    self.state, self.remote_finalized, self.fault = "stopped", True, None
                self.haptics.append("double")
        elif g == "double":
            if self.state == "recording":
                after = ("flag", {"t_ms": self.t_ms()})
                self.haptics.append("ack")
        elif g == "hold_start":
            if self.state == "recording":
                self.state = "asking"
                after = ("ask", {"phase": "start", "t_ms": self.t_ms()})
        elif g == "hold_end":
            if self.state == "asking":
                self.state = "recording"
                after = ("ask", {"phase": "end", "t_ms": self.t_ms()})
        elif g == "hold_3s":
            self._capture_stop()
            self.pending_start = None
            self.armed_at = None
            self.state = "off"
            self._event("key", None, {"gesture": g})
            self.connected = False
            self.off = True
            return
        self._event("key", None, {"gesture": g})
        if after:
            self._event(after[0], None, after[1])
        self._service()

    def set_battery(self, pct: int, charging: bool) -> None:
        self.battery_pct, self.charging = max(0, min(100, int(pct))), bool(charging)
        self._service()

    def set_led_ok(self, ok: bool) -> None:
        self.led_ok = ok
        self._service()

    def advance(self, ms: int) -> None:
        end = self.now_ms + ms
        while self.now_ms + TICK_MS <= end:
            self.now_ms += TICK_MS
            self._service()
        self.now_ms = end

    # ------------------------------------------------------------------ the tick
    def _service(self) -> None:
        if self.off:
            return
        # 1. capture gate enforcement (sk_rec_enforce): LED lost while capturing -> fault.
        if self.capture and not self.led_ok:
            self._fault("indicator_lost")
        # 2. pending start: bring capture up through the gate.
        if self.state == "connecting" and self.pending_start is not None:
            rid = self.pending_start
            code = self._capture_start()
            self.pending_start = None
            if code:
                self._fault(code, rid)
            else:
                self.state = "recording"
                self.haptics.append("rec_start")   # local start pulse, felt on every start (firmware too)
                self._event("state", rid)
        # 3. armed timeout.
        if self.state == "armed" and self.armed_at is not None and \
                self.now_ms - self.armed_at >= ARM_TIMEOUT_MS:
            self.state, self.armed_at = "idle", None
            self._event("state", None)
        # 4. battery report: on change, at most once per minute (charging edges immediately).
        if self.connected and (self.battery_pct, self.charging) != \
                (self.reported_pct, self.reported_charging):
            if self.charging != self.reported_charging or \
                    self.now_ms - self.battery_emit_ms >= BATTERY_MIN_INTERVAL_MS:
                self.reported_pct, self.reported_charging = self.battery_pct, self.charging
                self.battery_emit_ms = self.now_ms
                self._event("battery", None)

    # ------------------------------------------------------------------ audio
    def capture_stream(self) -> str | None:
        """The audio stream currently captured, or None. Audio exists only while capturing."""
        if not (self.capture and self.connected):
            return None
        return {"recording": "session", "asking": "ask"}.get(self.state)

    def next_chunk_seq(self) -> int:
        self.chunk_seq += 1
        return self.chunk_seq

    def skip_chunk_seq(self, n: int) -> None:
        """Chunks captured but never sent: their numbers are used up, so a host sees the loss as a gap."""
        self.chunk_seq += max(0, n)


# ---------------------------------------------------------------------- fixture replay
def apply_sim(model: BandModel, sim: dict) -> None:
    s = sim["stim"]
    if s == "connect":
        model.connect()
    elif s == "drop_link":
        model.drop_link()
    elif s in GESTURES:
        model.gesture(s)
    elif s == "battery":
        model.set_battery(sim["pct"], sim["charging"])
    elif s == "advance":
        model.advance(sim["ms"])
    elif s == "led_fail":
        model.set_led_ok(False)
    else:
        raise ValueError(f"unknown stim {s!r}")


def model_from_boot(sim: dict) -> BandModel:
    assert sim["stim"] == "boot"
    return BandModel(device_id=sim["device_id"], boot_id=sim["boot_id"],
                     battery_pct=sim["battery_pct"], charging=sim["charging"])
