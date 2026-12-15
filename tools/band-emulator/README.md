# TALIA Band emulator

A software stand-in for the TALIA Band that speaks `talia-band/0.1` ([`docs/protocol.md`](../../docs/protocol.md)) over TCP. It wraps `band_model.py`, the same state machine the firmware mirrors and the fixtures in `protocol/fixtures/` replay, with a real-time clock, synthetic audio and a button/battery control API. Use it to develop and test the TALIA desktop host without hardware.

Everything is loopback only: both listeners bind `127.0.0.1` and there is no flag to change that. Python 3.12, standard library only; `--codec 20` also needs a C compiler (below).

## Run

```sh
uv run tools/band-emulator/band_emulator.py
```

| Flag | Default | |
|---|---|---|
| `--device-id` | `band-3f9a1c` | |
| `--battery` | `82` | initial battery percent |
| `--port` | `47800` | device TCP port (host is always 127.0.0.1) |
| `--control-port` | `47801` | control HTTP port (host is always 127.0.0.1) |
| `--no-audio` | off | do not stream synthetic audio |
| `--codec` | `0` | `0` = PCM16; `20` = Opus, encoded with the firmware's own encoder (below) |
| `--log-level` | `INFO` | state transitions and local haptic patterns go to stderr; audio is never logged |

One host connection at a time: a second connection while one is active is closed immediately. Boot id starts at `boot-1`.

## Example

```sh
# terminal 1
uv run tools/band-emulator/band_emulator.py

# terminal 2: device side (newline-delimited JSON)
nc 127.0.0.1 47800
# <- {"type":"hello","contract":"talia-band/0.1",...,"connection_id":"connection-1",...}
# -> {"type":"command","command":{"contract":"talia-band/0.1","device_id":"band-3f9a1c","connection_id":"connection-1","request_id":"request-1","seq":1,"session_id":null,"op":"status","body":{}}}
# <- {"type":"response","request_id":"request-1","accepted":true,"event":{...}}

# terminal 3: press the button
curl -X POST 127.0.0.1:47801/press
curl 127.0.0.1:47801/state
```

## Control API (127.0.0.1:47801)

| Request | Effect |
|---|---|
| `POST /press` | gesture `press` (arms, stops locally); while off, wakes the device (fresh boot `boot-N+1`) |
| `POST /double` | gesture `double` (flag while recording) |
| `POST /hold` | gesture `hold_start` (ask while recording) |
| `POST /release` | gesture `hold_end` |
| `POST /hold3s` | gesture `hold_3s`: capture off, device off, host connection closed, new connections closed until `/press` |
| `POST /battery?pct=NN[&charging=true\|false]` | set battery (0..100); charging unchanged if omitted |
| `POST /drop-link` | close the host connection (device sees link loss) |
| `GET /state` | `{"state","session_id","fault","capture_active","rec_indicator","connected","connection_id","boot_id","battery_pct","charging","off","audio_gaps"}`; `audio_gaps` = `{"late","backpressure"}`, the chunks this session's `chunk_seq` skipped and why |

Replies are `200` with a small JSON body (`{"ok":true,...state}`), `404` unknown path, `405` wrong method, `400` bad parameters, `403` refused client (below). Gestures while the device is off (other than `/press`) are acknowledged and ignored. Device lines caused by a gesture are flushed to the host immediately.

The control API presses the Band's button, so it refuses browsers. A request needs exactly one `Host` header equal to `127.0.0.1:<control port>` or `localhost:<control port>` (blocks DNS rebinding) and no `Origin` header (blocks cross-site requests from any web page; browsers send `Origin` on every cross-origin POST). Otherwise it gets `403` and nothing happens. `curl` and local smoke scripts send `Host: 127.0.0.1:47801` and no `Origin`, so they are unaffected.

## Audio

While capture is active in `recording` or `asking`, one line every 20 ms (protocol section 5):

```json
{"type":"audio","stream":"session","session_id":"...","chunk_seq":1,"codec":0,"sample_rate_hz":16000,"t_ms":0,"data":"<base64 of 640 bytes>"}
```

`stream` is `session` while recording and `ask` while holding; `chunk_seq` is shared by both streams and restarts per session. If the host stops reading (more than 1 MiB unsent), the chunks it could not send are dropped but still use up their `chunk_seq` and `t_ms`, so the host sees a gap (protocol section 5), as the firmware's queue does (`audio_gaps.backpressure`). The emulator's own lateness (its process descheduled on a busy machine) is not a Band behaviour: up to `MAX_CATCH_UP_S` (2 s) behind, it sends the backlog in a burst with every `chunk_seq`; only beyond that does it skip ahead, leaving a gap (`audio_gaps.late`). The payload is 320 samples of PCM16 little endian, a deterministic synthetic voice-like signal (120-220 Hz harmonics, ~4 Hz syllable envelope, 0.3-0.6 s silent gaps) with continuous phase.

### Codec 20 (Opus)

`--codec 20` makes the emulator report `codec: 20` in `hello` and every snapshot, and each audio line's `data` is then one Opus packet for the same 20 ms of synthetic audio: 79 bytes, TOC `0xB1`, exactly what the Band sends as one BLE audio payload (protocol section 5). `chunk_seq`, `t_ms` and `stream` follow the same rules as codec 0. The encoder restarts at `chunk_seq` 1 of every session, as the firmware's does.

The encoder is the firmware's, not a look-alike: `band_opus.py` compiles `firmware/band/core/band_codec.c` and the vendored libopus 1.5.2 (`firmware/vendor/opus`, fixed point, `band_opus_config.h`) into `firmware/build/emulator/libband_opus-<hash>.so` (git-ignored) and calls it with `ctypes`. The settings are the Band's (RESTRICTED_LOWDELAY, 32 kbit/s CBR, complexity 3, voice, wideband) and the packets are bit-identical to the firmware's: `tests/test_opus.py` encodes the firmware's test vector and compares it with `protocol/fixtures/audio/opus-tv.packets`. The library is built on first use (about 3 s on a typical host, before the emulator listens) and rebuilt only when a source, `$CC` or the flags change. It needs a C compiler (`$CC`, else `cc`) on Linux or macOS; `python3 tools/band-emulator/band_opus.py --build` builds it ahead of time.

## Tests

```sh
uv run --with pytest pytest tools/band-emulator/tests -q
```

`test_fixtures.py` replays every fixture against the model on a virtual clock and checks invariants plus `gen_fixtures.py --check`; `test_server.py` drives the real sockets (codec 0 and codec 20); `test_opus.py` checks the codec-20 encoder against the firmware's test vector. The protocol fixtures stay codec 0. To regenerate fixtures after a deliberate model change:

```sh
python3 tools/band-emulator/gen_fixtures.py          # rewrite
python3 tools/band-emulator/gen_fixtures.py --check  # fail if a fixture would change
```

## Limitations

- Audio is synthetic; there is no microphone and nothing is real speech.
- `band_model.py` and the C firmware (`firmware/band/core`) are separate implementations of the same rules; both replay `protocol/fixtures/`, so they check each other. It is not a BLE emulator: it covers the USB/TCP framing only.
- Timing follows wall-clock time on a 10 ms tick; audio chunk pacing is best-effort asyncio.
- Single host connection, loopback only, no authentication. The control API refuses browsers (Host/Origin check above). The TCP device port (47800) is a raw JSON-line socket with no such check, as the protocol has no pairing on this dev transport; any local process can drive it.
- No BLE pairing window, bonding or LESC: those exist only on the BLE transport (see [protocol.md §1](../../docs/protocol.md#1-transports)).
