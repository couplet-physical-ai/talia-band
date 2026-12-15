"""Codec 20: the emulator's encoder is the firmware's (band_opus.py), checked against the pinned test vector in
protocol/fixtures/audio (written and checked by firmware/band/host test "opus")."""
from __future__ import annotations

import struct
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "band-emulator"))
import band_opus  # noqa: E402

AUDIO = ROOT / "protocol" / "fixtures" / "audio"


def packets(raw: bytes) -> list[bytes]:
    out, i = [], 0
    while i < len(raw):
        (n,) = struct.unpack_from("<H", raw, i)
        out.append(raw[i + 2:i + 2 + n])
        i += 2 + n
    assert i == len(raw)
    return out


def fnv1a64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def test_vector_files_match_the_pinned_hash():
    pkts = packets((AUDIO / "opus-tv.packets").read_bytes())
    assert len(pkts) == 150
    assert all(len(p) == band_opus.PACKET_BYTES and p[0] == 0xB1 for p in pkts)
    assert fnv1a64(b"".join(pkts)) == 0x0372B0A5B0DB0168      # OPUS_TV_FNV in firmware/band/host/test_main.c
    assert len((AUDIO / "opus-tv.input.pcm").read_bytes()) == 150 * band_opus.CHUNK_SAMPLES * 2
    assert len((AUDIO / "opus-tv.decoded.pcm").read_bytes()) == 150 * band_opus.CHUNK_SAMPLES * 2


def test_encoder_is_bit_exact_with_the_firmware():
    pcm = (AUDIO / "opus-tv.input.pcm").read_bytes()
    want = packets((AUDIO / "opus-tv.packets").read_bytes())
    enc = band_opus.Encoder()
    step = band_opus.CHUNK_SAMPLES * 2
    got = [enc.encode(pcm[i:i + step]) for i in range(0, len(pcm), step)]
    assert got == want
    # reset() gives a fresh encoder: the same input gives the same packets again
    enc.reset()
    assert [enc.encode(pcm[i:i + step]) for i in range(0, 10 * step, step)] == want[:10]


def test_encoder_rejects_a_wrong_chunk_size():
    enc = band_opus.Encoder()
    with pytest.raises(ValueError):
        enc.encode(b"\0" * 638)


def test_build_is_cached():
    assert band_opus.build() == band_opus.build() == band_opus.library_path()
    assert band_opus.library_path().exists()
