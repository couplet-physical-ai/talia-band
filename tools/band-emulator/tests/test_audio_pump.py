"""The audio pump's catch-up: the emulator's own lateness must not become a gap in chunk_seq.

A CI runner can deschedule the emulator for more than half a second. A Band's microphone keeps sampling
meanwhile, so the emulator sends the backlog in a burst instead of skipping chunk numbers; only lateness
beyond MAX_CATCH_UP_S, or a host that stops reading, leaves a gap, and /state says which.
"""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import band_emulator  # noqa: E402


from test_server import _recording_emulator  # noqa: E402


def step(emu, clock: dict, seconds: float) -> None:
    """Wall clock and device clock move together, as in _tick_loop."""
    clock["t"] += seconds
    emu.model.advance(round(seconds * 1000))
    emu._pump_audio(clock["t"])


def run_for(emu, clock: dict, seconds: float) -> None:
    for _ in range(round(seconds / band_emulator.TICK_S)):
        step(emu, clock, band_emulator.TICK_S)


def seqs(w) -> list[int]:
    return [line["chunk_seq"] for line in w.lines if line["type"] == "audio"]


@pytest.mark.parametrize("codec", [0, 20])
def test_a_stall_shorter_than_the_catch_up_window_leaves_no_gap(codec):
    emu, w = _recording_emulator(codec)
    clock = {"t": 1000.0}
    emu._pump_audio(clock["t"])               # starts the audio clock
    run_for(emu, clock, 0.5)
    # The process is descheduled for 0.7 s (CI did this: 32 chunks went missing), then runs again.
    step(emu, clock, 0.7)
    run_for(emu, clock, 0.5)
    got = seqs(w)
    assert got == list(range(1, len(got) + 1)), "every chunk_seq was sent, in order"
    assert len(got) >= int(1.6 / 0.02)
    assert all(b["t_ms"] - a["t_ms"] == band_emulator.CHUNK_MS for a, b in zip(w.lines, w.lines[1:]))
    assert emu.state_dict()["audio_gaps"] == {"late": 0, "backpressure": 0}


def test_lateness_beyond_the_window_is_a_counted_gap():
    emu, writer = _recording_emulator(0)
    clock = {"t": 1000.0}
    emu._pump_audio(clock["t"])
    run_for(emu, clock, 0.2)
    step(emu, clock, band_emulator.MAX_CATCH_UP_S + 1.0)
    run_for(emu, clock, 0.3)
    got = seqs(writer)
    gaps = emu.state_dict()["audio_gaps"]
    assert gaps["late"] > 0 and gaps["backpressure"] == 0
    assert got[-1] - len(got) == gaps["late"], "the skipped numbers are exactly the late gap"


def test_a_host_that_stops_reading_is_counted_as_backpressure():
    emu, writer = _recording_emulator(0)
    clock = {"t": 1000.0}
    emu._pump_audio(clock["t"])
    run_for(emu, clock, 0.1)
    writer.transport.buffered = band_emulator.MAX_WRITE_BUFFER + 1
    run_for(emu, clock, 0.1)
    writer.transport.buffered = 0
    run_for(emu, clock, 0.1)
    gaps = emu.state_dict()["audio_gaps"]
    assert gaps["backpressure"] > 0 and gaps["late"] == 0
    got = seqs(writer)
    assert got[-1] - len(got) == gaps["backpressure"]


def test_audio_captured_during_a_stall_keeps_its_stream_when_a_press_arrives_late(monkeypatch):
    """Frozen while the button is held, then the release is handled first thing after the stall: the backlog
    was captured while asking, so it goes out as `ask` before the release applies (not relabelled `session`)."""
    emu, w = _recording_emulator(0)
    clock = {"t": 1000.0}
    monkeypatch.setattr(band_emulator.time, "monotonic", lambda: clock["t"])
    emu._last_tick = clock["t"]
    emu._tick(clock["t"])

    def ticks(seconds):
        for _ in range(round(seconds / band_emulator.TICK_S)):
            clock["t"] += band_emulator.TICK_S
            emu._tick(clock["t"])

    ticks(0.3)
    assert emu.route("POST", "/hold")[0] == 200
    ticks(0.2)
    assert emu.model.capture_stream() == "ask"
    clock["t"] += 0.7                                  # descheduled mid-hold
    assert emu.route("POST", "/release")[0] == 200     # handled before the next tick
    ticks(0.3)
    audio = [line for line in w.lines if line["type"] == "audio"]
    assert [a["chunk_seq"] for a in audio] == list(range(1, len(audio) + 1))
    streams = [a["stream"] for a in audio]
    first_ask = streams.index("ask")
    last_ask = len(streams) - 1 - streams[::-1].index("ask")
    assert all(s == "ask" for s in streams[first_ask:last_ask + 1]), "one unbroken ask run"
    assert (last_ask - first_ask + 1) * band_emulator.CHUNK_MS >= 850, "the stalled 0.7 s stays in the ask"
    assert streams[-1] == "session"
    assert emu.state_dict()["audio_gaps"] == {"late": 0, "backpressure": 0}
