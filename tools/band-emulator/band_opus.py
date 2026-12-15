#!/usr/bin/env python3
"""Codec 20 (Opus) for the emulator: the firmware's own encoder, not a look-alike.

firmware/band/core/band_codec.c and the vendored libopus 1.5.2 (firmware/vendor/opus, fixed point, configured by
band_opus_config.h) are compiled once into a shared library under firmware/build/emulator/ and called through
ctypes. The settings are therefore exactly the Band's (RESTRICTED_LOWDELAY, 32 kbit/s CBR, complexity 3, two
10 ms frames per 79-byte packet) and the packets are bit-identical to the firmware's for the same input
(tests/test_opus.py checks protocol/fixtures/audio/opus-tv.packets).

The library is rebuilt only when a source, the compiler or the flags change (the file name carries a hash of all
three). Needs a C compiler (`$CC`, else `cc`); Linux and macOS. Standard library only.

    python3 tools/band-emulator/band_opus.py --build    # build now and print the library path
"""
from __future__ import annotations

import ctypes
import hashlib
import os
import shlex
import subprocess
import sys
import tempfile
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
FW = ROOT / "firmware"
OPUS = FW / "vendor" / "opus"
CORE = FW / "band" / "core"
SHIM = HERE / "opus_shim.c"
OUT = FW / "build" / "emulator"

FRAME_SAMPLES = 160                  # BAND_OPUS_FRAME_SAMPLES: 10 ms at 16 kHz
CHUNK_SAMPLES = 2 * FRAME_SAMPLES    # one 20 ms chunk = one packet
PACKET_BYTES = 79                    # BAND_OPUS_PACKET_BYTES at 32 kbit/s CBR
MAX_PACKET = 128                     # BAND_OPUS_MAX_PACKET

_CFLAGS = ["-std=c11", "-O2", "-fPIC", "-w"]
_lock = threading.Lock()
_lib: ctypes.CDLL | None = None


def _compiler() -> list[str]:
    return shlex.split(os.environ.get("CC") or "cc")


def _sources() -> list[tuple[Path, list[str]]]:
    """(source, extra flags): libopus with band_opus_config.h forced in, as firmware/band/host/run_tests.sh does."""
    inc = ["-I" + str(p) for p in (OPUS / "include", OPUS / "celt", OPUS / "silk", OPUS / "silk" / "fixed",
                                   OPUS / "src")]
    opus_flags = ["-include", str(CORE / "band_opus_config.h"), *inc]
    core_flags = ["-I" + str(CORE), "-I" + str(FW / "vendor" / "signal-key-core"), "-I" + str(OPUS / "include")]
    srcs = [(p, opus_flags) for p in sorted(OPUS.rglob("*.c"))]
    srcs += [(CORE / "band_codec.c", core_flags), (SHIM, core_flags)]
    return srcs


def _digest(srcs: list[tuple[Path, list[str]]]) -> str:
    h = hashlib.sha256()
    h.update(repr((_compiler(), _CFLAGS, sys.platform)).encode())
    headers = sorted(OPUS.rglob("*.h")) + sorted(CORE.glob("*.h")) + sorted((FW / "vendor" / "signal-key-core").glob("*.h"))
    for p in [s for s, _ in srcs] + headers:
        h.update(str(p.relative_to(ROOT)).encode())
        h.update(p.read_bytes())
    return h.hexdigest()[:16]


def library_path() -> Path:
    return OUT / f"libband_opus-{_digest(_sources())}.so"


def build() -> Path:
    """Builds the library if it is missing; returns its path. Safe to call from several processes at once."""
    srcs = _sources()
    lib = OUT / f"libband_opus-{_digest(srcs)}.so"
    if lib.exists():
        return lib
    OUT.mkdir(parents=True, exist_ok=True)
    cc = _compiler()
    with tempfile.TemporaryDirectory(dir=OUT) as tmp:
        def compile_one(item: tuple[int, tuple[Path, list[str]]]) -> str:
            i, (src, flags) = item
            obj = os.path.join(tmp, f"{i:04d}.o")
            subprocess.run([*cc, *_CFLAGS, *flags, "-c", str(src), "-o", obj], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            return obj
        try:
            with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
                objs = list(pool.map(compile_one, enumerate(srcs)))
            part = os.path.join(tmp, "lib.so")
            subprocess.run([*cc, "-shared", "-o", part, *objs, "-lm"], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        except FileNotFoundError as e:
            raise RuntimeError(f"codec 20 needs a C compiler ($CC or cc): {e}") from e
        except subprocess.CalledProcessError as e:
            raise RuntimeError(f"building the Opus library failed: {e.stderr.decode(errors='replace')[-2000:]}") from e
        os.replace(part, lib)   # atomic: a concurrent build of the same sources writes the same file
    return lib


def _load() -> ctypes.CDLL:
    global _lib
    with _lock:
        if _lib is None:
            lib = ctypes.CDLL(str(build()))
            lib.band_opus_init.restype = ctypes.c_int
            lib.band_opus_init.argtypes = []
            lib.band_opus_reset.restype = ctypes.c_int
            lib.band_opus_reset.argtypes = []
            lib.band_opus_encode.restype = ctypes.c_int
            lib.band_opus_encode.argtypes = [ctypes.POINTER(ctypes.c_int16), ctypes.c_size_t,
                                             ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t]
            if lib.band_opus_init() != 0:
                raise RuntimeError("band_opus_init failed")
            _lib = lib
        return _lib


class Encoder:
    """The Band's codec-20 encoder. band_codec.c keeps one static encoder per process, so every Encoder shares it:
    use one at a time (the emulator has one host link). Call reset() at the start of each session, as the
    firmware does (hal_xiao.cpp send_opus: chunk_seq 1 or a new link)."""

    def __init__(self) -> None:
        self._lib = _load()
        self.reset()

    def reset(self) -> None:
        if self._lib.band_opus_reset() != 0:
            raise RuntimeError("band_opus_reset failed")

    def encode(self, pcm16le: bytes) -> bytes:
        """One 20 ms chunk (320 samples, 640 bytes PCM16 LE) -> one Opus packet (79 bytes)."""
        if len(pcm16le) != 2 * CHUNK_SAMPLES:
            raise ValueError(f"need {2 * CHUNK_SAMPLES} bytes, got {len(pcm16le)}")
        pcm = (ctypes.c_int16 * CHUNK_SAMPLES).from_buffer_copy(pcm16le)
        out = (ctypes.c_uint8 * MAX_PACKET)()
        with _lock:
            n = self._lib.band_opus_encode(pcm, CHUNK_SAMPLES, out, MAX_PACKET)
        if n <= 0:
            raise RuntimeError(f"band_opus_encode failed ({n})")
        return bytes(out[:n])


if __name__ == "__main__":
    if sys.argv[1:] != ["--build"]:
        print(__doc__.strip().splitlines()[-1].strip(), file=sys.stderr)
        sys.exit(2)
    print(build())
