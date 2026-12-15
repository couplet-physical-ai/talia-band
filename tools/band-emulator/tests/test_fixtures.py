"""Replay protocol/fixtures/*.jsonl against band_model.BandModel and unit-test strictness."""
from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).resolve().parent
EMU = HERE.parent
ROOT = EMU.parent.parent
sys.path.insert(0, str(EMU))
import band_model  # noqa: E402

FIXTURES = sorted((ROOT / "protocol" / "fixtures").glob("*.jsonl"))


def check_invariants(m: band_model.BandModel) -> None:
    assert not m.capture or m.led_on, "capture_active without rec_indicator"
    assert m.state not in {"recording", "asking"} or m.capture, "recording/asking without capture"


def drained(m):
    return [x for x in m.drain() if x.get("type") != "audio"]


def test_fixtures_present():
    assert len(FIXTURES) >= 12


@pytest.mark.parametrize("path", FIXTURES, ids=lambda p: p.name)
def test_fixture_replay(path: Path):
    rows = [json.loads(line) for line in path.read_text().splitlines() if line.strip()]
    assert rows[0]["dir"] == "sim" and rows[0]["msg"]["stim"] == "boot"
    m = band_model.model_from_boot(rows[0]["msg"])
    i = 1
    while i < len(rows):
        row = rows[i]
        if row["dir"] == "sim":
            band_model.apply_sim(m, row["msg"])
        elif row["dir"] == "h2d":
            m.handle_line(json.dumps(row["msg"]))
        else:
            pytest.fail(f"{path.name}:{i + 1}: d2h line with no preceding input")
        check_invariants(m)
        i += 1
        expected = []
        while i < len(rows) and rows[i]["dir"] == "d2h":
            expected.append(rows[i]["msg"])
            i += 1
        got = drained(m)
        assert got == expected, f"{path.name}: mismatch after line {i - len(expected)}"
    assert drained(m) == []


def test_gen_fixtures_check():
    r = subprocess.run([sys.executable, str(EMU / "gen_fixtures.py"), "--check"],
                       capture_output=True, text=True, cwd=ROOT)
    assert r.returncode == 0, r.stdout + r.stderr


# ---------------------------------------------------------------------- unit tests
def new_model() -> band_model.BandModel:
    m = band_model.BandModel()
    m.connect()
    m.drain()
    return m


def cmd(m, rid, op, body=None, session=None, seq=None):
    return json.dumps({"type": "command", "command": {
        "contract": band_model.CONTRACT, "device_id": m.device_id,
        "connection_id": m.connection_id, "request_id": rid,
        "seq": m.next_seq if seq is None else seq, "session_id": session, "op": op,
        "body": {} if body is None else body}})


CONSENT = {"recording": True, "talk_back": False, "destination": "transcription-backend",
           "retention": "transcription-backend-default"}


def send(m, line):
    m.handle_line(line)
    out = m.drain()
    assert len(out) == 1
    return out[0]


def test_history_full_reserves_stop():
    m = new_model()
    assert send(m, cmd(m, "r-0", "consent", CONSENT, "s-1"))["accepted"]
    for n in range(1, 1023):
        assert send(m, cmd(m, f"r-{n}", "status"))["accepted"]
    assert len(m.seen_requests) == 1023
    assert send(m, cmd(m, "r-x1", "status")) == {"type": "response", "accepted": False,
                                                  "code": "history_full"}
    assert send(m, cmd(m, "r-x2", "consent", CONSENT, "s-2"))["code"] == "history_full"
    r = send(m, cmd(m, "r-stop", "stop", None, "s-1"))
    assert r["accepted"] and r["event"]["state"] == "stopped"


def invalid(m, line):
    assert send(m, line) == {"type": "response", "accepted": False, "code": "invalid_envelope"}


def test_duplicate_key_invalid_envelope():
    m = new_model()
    good = json.loads(cmd(m, "r-1", "status"))["command"]
    dup = ('{"type":"command","command":' + json.dumps(good)[:-1] + ',"op":"status"}}')
    invalid(m, dup)
    invalid(m, '{"type":"command","type":"command","command":{}}')


def test_nan_invalid_envelope():
    m = new_model()
    line = cmd(m, "r-1", "status").replace('"seq": 1', '"seq": NaN')
    assert "NaN" in line
    invalid(m, line)
    invalid(m, cmd(m, "r-1", "status").replace('"seq": 1', '"seq": Infinity'))


def test_float_seq_stale_sequence():
    m = new_model()
    line = cmd(m, "r-1", "status").replace('"seq": 1', '"seq": 1.0')
    assert "1.0" in line
    assert send(m, line)["code"] == "stale_sequence"
    assert m.next_seq == 1 and not m.seen_requests


def test_long_line_invalid_envelope():
    m = new_model()
    line = cmd(m, "r-1", "status", {"pad": "x" * 1100})
    assert len(line.encode()) > band_model.MAX_LINE
    invalid(m, line)
    assert m.next_seq == 1


def test_blank_lines_ignored():
    m = new_model()
    for line in ("", "\r", "  \t"):
        m.handle_line(line)
    assert m.drain() == [] and m.next_seq == 1


def test_nesting_bound_matches_firmware():
    m = new_model()
    ok = "[" * 29 + "]" * 29          # outer + command + body + 29 = 32 levels
    deep = "[" * 30 + "]" * 30        # 33 levels
    base = cmd(m, "r-1", "status", {"x": 0})
    assert send(m, base.replace('{"x": 0}', '{"x": ' + ok + '}'))["code"] == "invalid_body"
    invalid(m, base.replace('{"x": 0}', '{"x": ' + deep + '}'))


def test_start_plays_rec_start_haptic():
    m = new_model()
    assert send(m, cmd(m, "r-1", "consent", CONSENT, "s-1"))["accepted"]
    assert "rec_start" not in m.haptics
    m.handle_line(cmd(m, "r-2", "start", None, "s-1"))
    m.drain()
    assert m.state == "recording" and m.haptics.count("rec_start") == 1
    assert send(m, cmd(m, "r-3", "haptic", {"pattern": "rec_start"}))["code"] == "invalid_body"
    # a start the gate refuses never plays it
    m = new_model()
    m.set_led_ok(False)
    assert send(m, cmd(m, "r-1", "consent", CONSENT, "s-1"))["accepted"]
    m.handle_line(cmd(m, "r-2", "start", None, "s-1"))
    m.drain()
    assert m.state == "fault" and "rec_start" not in m.haptics and "error" in m.haptics
