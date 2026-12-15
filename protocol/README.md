# `talia-band/0.1` fixtures

Canonical device/host transcripts for the contract in [`docs/protocol.md`](../docs/protocol.md). The Band
firmware host tests (`firmware/band/host`), the emulator (`tools/band-emulator`) and the TALIA desktop host
(`couplet-physical-ai/talia-desktop`) replay these files. If your implementation disagrees with a fixture,
the fixture wins until a protocol PR changes both.

## Line format

One JSON object per line:

| `dir` | `msg` | Meaning |
|---|---|---|
| `h2d` | a host line, e.g. `{"type":"command","command":{...}}` | the host writes this line to the device |
| `d2h` | a device line (`hello`, `response`, `event`) | the device must send exactly this, in this order |
| `sim` | `{"stim":...}` | a local, physical stimulus with no wire message (see below) |

Compare **parsed JSON values**, not bytes: key order and whitespace are not significant, but every key and
value is (an extra or missing key is a mismatch). Device `{"type":"audio",...}` lines are never part of a
fixture; a replayer drops them before comparing.

### `sim` stimuli

| `stim` | Fields | Device-side meaning |
|---|---|---|
| `boot` | `device_id`, `boot_id`, `battery_pct`, `charging` | Always the first line. Fresh boot at device time 0 ms with these identities and battery |
| `connect` | | A host link comes up (BLE: TX notifications enabled on a bonded link). The device sends `hello` with the next `connection-N` and resets `seq` to 1 |
| `drop_link` | | The link is lost. Active states fault with `connection_lost`, `armed` returns to `idle`, nothing is sent |
| `press`, `double`, `hold_start`, `hold_end`, `hold_3s` | | A decoded button gesture (the firmware's `band_key` turns raw edges into these) |
| `battery` | `pct`, `charging` | The battery monitor's current value changes |
| `advance` | `ms` | Device time moves forward by `ms`, in 10 ms ticks (timers fire inside it) |
| `led_fail` | | The REC LED pad can no longer be driven high or read back high (stuck low) |

A host-side replayer skips `sim` lines: they explain why an unsolicited `d2h` line appears.
A device-side replayer applies them, then lets the device run one tick at the same time before reading
its output.

## Files

| Fixture | Covers |
|---|---|
| `happy-session-flag.jsonl` | `set_time`, press → `armed`, consent, start → `connecting` → `recording` (correlated to the start request), double press → `key` + `flag` with `t_ms`, stop → `stopping`, `finalized` → `stopped` |
| `denied-stale-seq.jsonl` | Reused, skipped and boolean `seq` denied; the next good command still uses `seq` 2 |
| `denied-reused-request-id.jsonl` | A reused `request_id` is denied even with the right `seq`; nothing is consumed |
| `link-loss-no-resume.jsonl` | Link loss while recording → `fault` `connection_lost`, capture off. Reconnect → `hello` `connection-2`, `seq` 1, still `fault`, `start` denied, host `stop` → `stopping`, `finalized` → `stopped` |
| `ask-hold.jsonl` | Hold while recording → `key` `hold_start` + `ask` `start` (state `asking`); release → `key` `hold_end` + `ask` `end` |
| `hold-3s-off.jsonl` | Hold through `hold_start` (ask) to `hold_3s` → capture off, state `off`, the link closes |
| `battery-event.jsonl` | Battery events: on change, at most once per 60 s (only the latest value), a charging edge immediately |
| `playback-unsupported.jsonl` | `playback` and consent with `talk_back: true` denied with `unsupported`; recording continues |
| `local-stop.jsonl` | A press while recording stops capture locally → `stopping`; the host then finalizes |
| `armed-timeout.jsonl` | A press re-arms the 30 s window; `armed` → `idle` after 30 s with no host |
| `indicator-fault.jsonl` | REC LED lost mid-recording → `fault` `indicator_lost`, capture off; a later start is refused by the gate → `fault` `indicator_unavailable` |
| `denials.jsonl` | Every envelope/body denial code in validation order, plus `invalid_state` and `replayed_session` |

## Denial codes (validation order)

Checks run in this order and the first failure is the reply; a denial has no side effect and consumes no
`seq`, `request_id` or session id. The reply is exactly `{"type":"response","accepted":false,"code":"…"}`.

| Code | When |
|---|---|
| `invalid_envelope` | Not one JSON object `{"type":"command","command":{…}}`, a duplicate key, a line over 1024 bytes, or the command does not have exactly the 8 fields. Also the answer to a line the device could not buffer (nothing consumed; resend it) |
| `incompatible_contract` | `contract` is not exactly `talia-band/0.1` |
| `wrong_device` | `device_id` is not this device |
| `stale_connection` | `connection_id` is not the current connection |
| `invalid_id` | `request_id` does not match `[a-z][a-z0-9-]{0,63}` |
| `replayed_request` | `request_id` was accepted before in this boot (across reconnects) |
| `stale_sequence` | `seq` is not an integer equal to the next sequence number (booleans and `1.0` are not integers) |
| `invalid_id` | `session_id` is neither `null` nor a valid ID |
| `unsupported` | `op` is `playback` (no speaker on the Band) |
| `unsupported_operation` | Any other unknown `op` |
| `history_full` | Replay history (1024 request ids, one slot reserved for a stop) is exhausted |
| `invalid_body` | `body` is not exactly the documented object for `op` |
| `consent_required` | consent with `recording` not `true`; start when not `consented` |
| `unsupported` | consent with `talk_back: true` |
| `stale_session` | `session_id` must be `null` (status, set_time, haptic) or the current session (start, stop, finalized) and is not |
| `invalid_state` | consent outside `idle`/`armed`/`stopped`; stop outside an active state; finalized outside `stopping` |
| `replayed_session` | consent reuses a session id from this boot |

## Regenerating

The device lines were produced by the emulator's state machine and reviewed by hand:

```sh
python3 tools/band-emulator/gen_fixtures.py          # rewrite
python3 tools/band-emulator/gen_fixtures.py --check  # CI: fail if a fixture would change
```

The C firmware replays the same files independently (`firmware/band/host/run_tests.sh`), so a change in
either implementation that alters the wire shows up as a fixture mismatch in the other.
