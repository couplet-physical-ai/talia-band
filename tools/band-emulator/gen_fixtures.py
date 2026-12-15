#!/usr/bin/env python3
"""Generate protocol/fixtures/*.jsonl from scripted scenarios run through band_model.

    python3 tools/band-emulator/gen_fixtures.py          write the fixtures
    python3 tools/band-emulator/gen_fixtures.py --check  exit 1 if any fixture differs

Scenarios list only the inputs (sim stimuli and host commands). The device lines are
produced by the model and then reviewed by hand; the firmware host tests replay the
same files against the C core, so the two implementations check each other.
"""
from __future__ import annotations

import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import band_model as bm  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT = ROOT / "protocol" / "fixtures"

DEV = "band-3f9a1c"
BOOT = {"stim": "boot", "device_id": DEV, "boot_id": "boot-1", "battery_pct": 82, "charging": False}
CONSENT = {"recording": True, "talk_back": False, "destination": "transcription-backend",
           "retention": "transcription-backend-default"}
UNIX = 1765237000000


class Script:
    def __init__(self):
        self.lines: list[tuple[str, dict]] = [("sim", dict(BOOT)), ("sim", {"stim": "connect"})]
        self.conn = "connection-1"
        self.seq = 1
        self.req = 0

    def sim(self, stim, **kw):
        self.lines.append(("sim", {"stim": stim, **kw}))
        if stim == "connect":
            self.conn = f"connection-{int(self.conn.split('-')[1]) + 1}"
            self.seq = 1
        return self

    def cmd(self, op, session=None, body=None, *, seq=None, request_id=None, ok=True, **override):
        if request_id is None:
            self.req += 1
            request_id = f"request-{self.req}"
        c = {"contract": bm.CONTRACT, "device_id": DEV, "connection_id": self.conn,
             "request_id": request_id, "seq": self.seq if seq is None else seq,
             "session_id": session, "op": op, "body": {} if body is None else body}
        c.update(override)
        self.lines.append(("h2d", {"type": "command", "command": c}))
        if ok:
            self.seq += 1
        return self

    def raw(self, msg):
        self.lines.append(("h2d", msg))
        return self


def run(script: Script) -> list[dict]:
    rows: list[dict] = []
    model = None
    for d, msg in script.lines:
        if d == "sim" and msg["stim"] == "boot":
            model = bm.model_from_boot(msg)
            rows.append({"dir": "sim", "msg": msg})
            continue
        rows.append({"dir": d, "msg": msg})
        if d == "sim":
            bm.apply_sim(model, msg)
        else:
            model.handle_line(json.dumps(msg, separators=(",", ":")))
        for out in model.drain():
            rows.append({"dir": "d2h", "msg": out})
    return rows


def happy_flag():
    s = Script()
    s.cmd("set_time", body={"unix_ms": UNIX})
    s.sim("press")
    s.cmd("consent", "session-1", CONSENT)
    s.cmd("start", "session-1")
    s.sim("advance", ms=5000)
    s.sim("double")
    s.sim("advance", ms=5000)
    s.cmd("stop", "session-1")
    s.cmd("finalized", "session-1", {"remote": "transcription-backend", "recording_id": "rec-0001"})
    s.cmd("status")
    return s


def stale_seq():
    s = Script()
    s.cmd("status")                       # seq 1 accepted
    s.cmd("status", ok=False, seq=1)      # stale (already used)
    s.cmd("status", ok=False, seq=3)      # stale (skips 2)
    s.cmd("status", ok=False, seq=True)   # a boolean is not a sequence number
    s.cmd("status")                       # seq 2 accepted: denials consumed nothing
    return s


def reused_request_id():
    s = Script()
    s.cmd("status", request_id="request-1")
    s.cmd("status", request_id="request-1", ok=False)   # replay, even with the next seq
    s.cmd("status", request_id="request-2")             # same seq 2, new id: accepted
    return s


def link_loss_no_resume():
    s = Script()
    s.cmd("consent", "session-1", CONSENT)
    s.cmd("start", "session-1")
    s.sim("advance", ms=2000)
    s.sim("drop_link")
    s.sim("advance", ms=1000)
    s.sim("connect")                      # new connection id, seq back to 1, hello
    s.cmd("status")                       # still fault: no auto-resume
    s.cmd("start", "session-1", ok=False)  # consent was consumed: denied
    s.cmd("stop", "session-1")            # reconcile: stopping (remote unresolved)
    s.cmd("finalized", "session-1", {"remote": "transcription-backend", "recording_id": "rec-0002"})
    return s


def ask_hold():
    s = Script()
    s.cmd("set_time", body={"unix_ms": UNIX})
    s.cmd("consent", "session-1", CONSENT)
    s.cmd("start", "session-1")
    s.sim("advance", ms=3000)
    s.sim("hold_start")
    s.sim("advance", ms=2500)
    s.sim("hold_end")
    s.sim("advance", ms=1000)
    s.cmd("stop", "session-1")
    return s


def hold3s_off():
    s = Script()
    s.cmd("consent", "session-1", CONSENT)
    s.cmd("start", "session-1")
    s.sim("advance", ms=1000)
    s.sim("hold_start")                   # becomes an ask first ...
    s.sim("advance", ms=2400)
    s.sim("hold_3s")                      # ... then 3 s: capture off, system off, link gone
    return s


def battery():
    s = Script()
    s.sim("battery", pct=82, charging=False)   # unchanged: nothing
    s.sim("battery", pct=81, charging=False)   # changed, but hello reported 82 just now: deferred
    s.sim("advance", ms=60000)                 # one minute after hello: 81 goes out
    s.sim("battery", pct=80, charging=False)
    s.sim("advance", ms=10000)                 # still rate limited
    s.sim("battery", pct=79, charging=False)
    s.sim("advance", ms=50000)                 # minute elapsed: only the latest (79)
    s.sim("battery", pct=79, charging=True)    # charging edge: immediate
    s.cmd("status")
    return s


def playback_unsupported():
    s = Script()
    s.cmd("consent", "session-1", CONSENT)
    s.cmd("start", "session-1")
    s.cmd("playback", "session-1", {"audio": {"encoding": "pcm_s16le", "sample_rate_hz": 16000,
                                              "channels": 1, "frames": 320, "synthetic": True}},
          ok=False)
    s.cmd("consent", "session-2", {**CONSENT, "talk_back": True}, ok=False)
    s.cmd("stop", "session-1")
    return s


def local_stop():
    s = Script()
    s.sim("press")
    s.cmd("consent", "session-1", CONSENT)
    s.cmd("start", "session-1")
    s.sim("advance", ms=4000)
    s.sim("press")                        # local escape: capture off without the host
    s.cmd("status")
    s.cmd("finalized", "session-1", {"remote": "transcription-backend", "recording_id": "rec-0003"})
    return s


def armed_timeout():
    s = Script()
    s.sim("press")
    s.sim("advance", ms=29990)
    s.sim("press")                        # re-arm refreshes the 30 s window
    s.sim("advance", ms=30000)
    s.cmd("status")
    return s


def indicator_fault():
    s = Script()
    s.cmd("consent", "session-1", CONSENT)
    s.cmd("start", "session-1")
    s.sim("advance", ms=1000)
    s.sim("led_fail")                     # REC LED pad can no longer be held on
    s.cmd("stop", "session-1")
    s.cmd("finalized", "session-1", {"remote": "transcription-backend", "recording_id": "rec-0004"})
    s.cmd("consent", "session-2", CONSENT)
    s.cmd("start", "session-2")           # refused by the gate: capture never starts
    return s


def denials():
    s = Script()
    s.raw({"type": "command"})                                          # no command
    s.raw({"type": "command", "command": {"op": "status"}})             # missing fields
    s.cmd("status", ok=False, contract="talia-band/0.2")
    s.cmd("status", ok=False, contract="signal-key.mock/0.2")
    s.cmd("status", ok=False, device_id="band-000000")
    s.cmd("status", ok=False, connection_id="connection-9")
    s.cmd("status", ok=False, request_id="Request-1")
    s.cmd("status", ok=False, session_id="Session")
    s.cmd("reboot", ok=False)
    s.cmd("status", ok=False, body={"verbose": True})
    s.cmd("status", "session-1", ok=False)
    s.cmd("start", "session-1", ok=False)
    s.cmd("consent", "session-1", {**CONSENT, "recording": False}, ok=False)
    s.cmd("consent", "session-1", {**CONSENT, "destination": "elsewhere"}, ok=False)
    s.cmd("consent", None, CONSENT, ok=False)
    s.cmd("haptic", body={"pattern": "siren"}, ok=False)
    s.cmd("set_time", body={"unix_ms": -5}, ok=False)
    s.cmd("finalized", "session-1", {"remote": "transcription-backend", "recording_id": "rec-1"}, ok=False)
    s.cmd("haptic", body={"pattern": "answer_ready"})                   # first accepted: seq 1
    s.cmd("consent", "session-1", CONSENT)
    s.cmd("consent", "session-2", CONSENT, ok=False)                    # already consented
    s.cmd("stop", "session-1")                                          # never started: stopped
    s.cmd("consent", "session-1", CONSENT, ok=False)                    # session ids single-use
    return s


SCENARIOS = {
    "happy-session-flag": happy_flag,
    "denied-stale-seq": stale_seq,
    "denied-reused-request-id": reused_request_id,
    "link-loss-no-resume": link_loss_no_resume,
    "ask-hold": ask_hold,
    "hold-3s-off": hold3s_off,
    "battery-event": battery,
    "playback-unsupported": playback_unsupported,
    "local-stop": local_stop,
    "armed-timeout": armed_timeout,
    "indicator-fault": indicator_fault,
    "denials": denials,
}


def render(rows: list[dict]) -> str:
    return "".join(json.dumps(r, separators=(",", ":")) + "\n" for r in rows)


def main() -> int:
    check = "--check" in sys.argv
    OUT.mkdir(parents=True, exist_ok=True)
    bad = 0
    for name, fn in SCENARIOS.items():
        text = render(run(fn()))
        path = OUT / f"{name}.jsonl"
        if check:
            if not path.exists() or path.read_text() != text:
                print(f"stale fixture: {path.relative_to(ROOT)}")
                bad += 1
        else:
            path.write_text(text)
            print(f"wrote {path.relative_to(ROOT)} ({text.count(chr(10))} lines)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
