# TALIA Band protocol: `talia-band/0.1`

**Status:** draft. This is the contract that the Band firmware, the TALIA desktop host (`couplet-physical-ai/talia-desktop`) and the Band emulator (`tools/band-emulator`) implement. Change it in one PR with fixtures, and bump the identifier for any envelope, state or safety change. v0.x needs **exact identifier equality**.

It is deliberately the **same envelope and safety model as the TALIA Key firmware (first-party, see `firmware/vendor/signal-key-core/PROVENANCE.md`)**, so one host adapter can drive both devices. The differences are a few Band-only operations and events, and a defined transport.

## 1. Transports

All transports carry the same **newline-delimited UTF-8 JSON** messages. Audio uses the transport's audio path.

| Transport | Control | Audio | Used by |
|---|---|---|---|
| **BLE** (production) | TALIA control service: host writes to `RX`, device notifies on `TX`. JSON lines, chunked to MTU−3; a message ends at `\n`. | Omi audio service, characteristic `19b10001` (notify). 3-byte header + payload (§5). | TALIA desktop host (btleplug) |
| **USB CDC** (desk) | JSON lines on the serial port | `{"type":"audio",…}` lines (§5) | TALIA desktop host |
| **TCP emulator** (dev/test) | `127.0.0.1:47800`, JSON lines | `{"type":"audio",…}` lines | All hosts, CI, demos |

### BLE GATT

| Service / characteristic | UUID | Properties |
|---|---|---|
| Omi audio service | `19b10000-e8f2-537e-4f6c-d104768a1214` | |
| ↳ audio data | `19b10001-e8f2-537e-4f6c-d104768a1214` | notify |
| ↳ codec | `19b10002-e8f2-537e-4f6c-d104768a1214` | read: `0` = PCM16 16 kHz mono, `20` = Opus 16 kHz, 10 ms frames |
| **TALIA control service** | `7a11a000-0b1d-4e5a-9c3f-5e1d2c3b4a00` | |
| ↳ RX (host → device) | `7a11a001-0b1d-4e5a-9c3f-5e1d2c3b4a00` | write, write without response |
| ↳ TX (device → host) | `7a11a002-0b1d-4e5a-9c3f-5e1d2c3b4a00` | notify |
| Battery | `0x180F` / `0x2A19` | read, notify |
| Device Information | `0x180A` (manufacturer, model `TALIA Band`, firmware and hardware revision; serial = `device_id`) | read; the serial needs an encrypted link |

The device advertises the name `TALIA Band` and the TALIA control service UUID whenever no host is connected, so bonded hosts can reconnect.

### Pairing, bonding and the host link

- **LE Secure Connections only, with bonding, 128-bit keys.** A legacy-pairing request, or one offering a key shorter than 16 bytes, is refused (the Band disconnects). A stored bond that is not LE Secure Connections is deleted when that host reconnects.
- **Association model: Just Works.** The Band has one button and no display or keyboard, so it declares the IO capability NoInputNoOutput. Numeric comparison needs a display on both devices and passkey entry needs a display or keyboard, so neither is possible. LE Secure Connections then uses Just Works: it protects against passive eavesdropping, but not against an active man-in-the-middle during pairing itself. The pairing window limits when that can happen.
- **Pairing window.** New bonds are accepted only for 90 s after a gesture on the Band. To open it, hold the side button while the Band wakes (a press wakes it from off; a reset also counts) and keep holding. 2 s after boot the motor gives three short pulses: the window is open. Release the button and pair from the host. The window closes after 90 s, after one new bond (one short pulse), or when the Band turns off, and it is closed at every boot. A button already held at boot produces no `key` gesture, so this cannot be confused with press, double, hold or hold 3 s, and holding past 3 s does not turn the Band off.
- **Outside the window** the Band refuses every pairing request by disconnecting, so only hosts that are already bonded can encrypt a link. An unknown peer can connect but can read or write nothing protected, and a connection still unencrypted after 15 s is dropped (so it cannot hold the Band's single connection).
- **Only an encrypted (bonded) link is a host link.** The control and audio characteristics, their CCCDs and the Device Information serial need an encrypted link. The host link counts as up (and `hello` is sent) when the link is encrypted and TX notifications are enabled (a bonded host's stored CCCD counts). It is lost on disconnect or when TX notifications are disabled. Any change of the radio link between two looks by the firmware, even a quick reconnect, is a new link: a new `connection_id`, `seq` from 1, and an active session faults `connection_lost` (§3).
- **Start pulse.** Whenever capture actually starts (state `recording`, REC LED confirmed on), the motor gives two long pulses, so the wearer feels every start, including one a host made. A host `haptic` command cannot cut it short.
- None of this adds a message: the window, the bonds and the haptics are invisible on the wire, and `talia-band/0.1` is unchanged. The USB and TCP transports have no pairing.

**Future work (not in `talia-band/0.1`).** A bonded host can still `consent` and `start` without a local action; the start pulse makes that felt, not impossible. Accepting `consent` only after a local press (`armed`) would close that gap, but it changes the state machine and the host flow, so it needs a new identifier, new fixtures and host changes. Also future work: a gesture that forgets all bonds, and a connect-time filter (advertising whitelist) so unbonded peers cannot connect at all.

## 2. Messages

```text
device → host  {"type":"hello", ...}                       once per connection, before anything else
host → device  {"type":"command","command":<command>}
device → host  {"type":"response","request_id":..., "accepted":true|false, "code"?:..., "event"?:<event>}
device → host  {"type":"event","event":<event>}            unsolicited state / key / battery
device → host  {"type":"audio", ...}                       USB/TCP only (BLE uses the audio characteristic)
```

### hello

```json
{"type":"hello","contract":"talia-band/0.1","model":"TALIA Band","device_id":"band-3f9a1c",
 "boot_id":"boot-7","connection_id":"connection-1","firmware":"0.1.0","hardware":"xiao-nrf52840-sense",
 "codec":0,"battery_pct":82}
```

### Command (same fields as `signal-key.mock/0.2`, `contract` = `talia-band/0.1`)

```json
{"contract":"talia-band/0.1","device_id":"band-3f9a1c","connection_id":"connection-1",
 "request_id":"request-1","seq":1,"session_id":null,"op":"status","body":{}}
```

IDs match `[a-z][a-z0-9-]{0,63}`. `seq` is exactly the next integer for this connection; reconnect resets it to 1. Wrong device or connection, a stale `seq`, a reused `request_id` or a malformed command is denied **before any side effect**, and the reply is only `{"type":"response","accepted":false,"code":"…"}` (no `request_id`, no state). A denied command consumes nothing. The device answers every host line with exactly one response, strictly in order, so a host correlates a denial by position. A line the device could not buffer (BLE keeps 8 pending lines) is answered `invalid_envelope` in its place; it consumed nothing, so the host may resend it with the same `seq` and `request_id`. An accepted reply is `{"type":"response","request_id":…,"accepted":true,"event":<snapshot, kind "state">}`. Request ids are remembered for the whole boot (1024, one slot reserved so a `stop` is never refused); session ids are single-use per boot (128). A host that uses them up gets `history_full` for everything except `stop` until the Band reboots (hold 3 s, then press). Since only bonded hosts reach the control service (§1), only a bonded host can do this. Denial codes and their validation order are listed in [`protocol/README.md`](../protocol/README.md).

| `op` | `session_id` | `body` | Notes |
|---|---|---|---|
| `status` | `null` | `{}` | Full snapshot |
| `consent` | new ID | `{"recording":true,"talk_back":false,"destination":"transcription-backend","retention":"transcription-backend-default"}` (exact) | Only from `idle`/`armed`/`stopped` → `consented`. `talk_back:true` is denied `unsupported`. (Signal Key's `paused` state needs playback, so it never occurs on the Band.) |
| `start` | current | `{}` | Only from `consented` → `connecting`; becomes `recording` only once the mic is up **and** the REC LED is confirmed on. That transition is an unsolicited `state` event carrying the start's `request_id`; if the gate refuses, the same correlated event reports `fault` |
| `stop` | current | `{}` | From `consented`/`connecting`/`recording`/`asking`/`fault`/`stopping`. Capture off immediately → `stopping` until the host sends `finalized` (→ `stopped` directly if `start` was never accepted) |
| `finalized` | current | `{"remote":"transcription-backend","recording_id":"…"}` | **Band addition.** Only from `stopping` with capture confirmed off. The host confirms remote finalization (upload accepted) → `stopped`, `remote_finalized:true`, `fault:null`. `recording_id` is 1–128 of `[A-Za-z0-9._:-]` |
| `set_time` | `null` | `{"unix_ms":1765237000000}` | **Band addition.** Aligns flag and audio timestamps: every `t_ms` is device ms since the last accepted `set_time` (since boot if none), so wall time = `unix_ms + t_ms` |
| `haptic` | `null` | `{"pattern":"ack"\|"double"\|"error"\|"answer_ready"}` | **Band addition** |

`playback` (talk-back) is **not supported** on the Band (no speaker). Deny it with `unsupported`.

### Event / snapshot

These are the `signal-key.mock/0.2` fields, plus `battery_pct`, `charging` and `codec`:

```json
{"contract":"talia-band/0.1","device_id":"band-3f9a1c","boot_id":"boot-7","connection_id":"connection-1",
 "event_seq":12,"request_id":"request-3","kind":"state","state":"recording","session_id":"session-4",
 "fault":null,"capture_active":true,"rec_indicator":true,"playback_active":false,
 "local_stop_confirmed":false,"remote_finalized":false,"battery_pct":81,"charging":false,"codec":0,
 "revision":{"firmware":"0.1.0","hardware":"xiao-nrf52840-sense","upstream":"transcription-backend-device-routes"},
 "capabilities":{"recording":true,"talk_back":false,"full_duplex":false,"offline_buffer":false,"flag":true,"ask":true}}
```

Every event carries the full snapshot, taken **after** the change it reports. `event_seq` counts the events actually sent in this boot (nothing is generated while no link is up). `local_stop_confirmed` is `!capture_active`; `remote_finalized` is `true` until a `start` is accepted and again after `finalized`.

**Band-only `kind` values** (unsolicited, `request_id` null). Each gesture sends one `key` event first; a `flag` or `ask` event, when the gesture causes one, follows it:

| kind | Extra fields | Meaning |
|---|---|---|
| `key` | `"gesture":"press"\|"double"\|"hold_start"\|"hold_end"\|"hold_3s"` | Raw button gesture. A press **never** starts capture by itself (IDLE + press → `armed`, which is only a request to the host, timing out after 30 s, exactly as Signal Key does) |
| `flag` | `"t_ms":<device ms since set_time>, "session_id"` | Double press while recording |
| `ask` | `"phase":"start"\|"end", "t_ms"` | Hold-to-talk. The session audio is paused during an ask, and ask audio is tagged `"stream":"ask"` |
| `battery` | `battery_pct`, `charging` | Sent when the value changes, or when the battery first falls below the low-battery warning (about 3.5 V, §3), at most once per 60 s (the latest value wins; `hello` counts as a report). A change of `charging` is sent immediately |

## 3. States

```text
boot → idle (capture off, no session)
idle|stopped --press--> armed --(host consent)--> consented --(host start)--> connecting --mic up + REC LED confirmed--> recording
idle|stopped --(host consent)--> consented            (a press is not required; it only asks the host)
armed --30 s with no consent--> idle                  (another press re-arms the 30 s window)
recording --double press--> recording (+flag event)
recording --hold--> asking --release--> recording
recording|asking|connecting --stop (host) | press (local)--> stopping --host finalized--> stopped
consented --stop (host) | press (local)--> stopped    (nothing was started, nothing to finalize)
consented|connecting|recording|asking|stopping --link lost--> fault connection_lost (capture off at once)
armed --link lost--> idle;  idle|stopped --link lost--> unchanged
recording|asking --LED readback fails--> fault indicator_lost;  connecting --gate refuses--> fault indicator_unavailable|mic_unavailable
recording|asking --mic delivers nothing for 250 ms--> fault mic_dead
fault --host stop--> stopping (or stopped if never started) --host finalized--> stopped
hold 3 s (any state) → capture off → state off (last event) → system off; waking is a new boot
battery below the cut-off (any state) → capture off as a local stop (stopping|stopped) → once confirmed off: state off (last event) → system off
```

**Low battery (device side, no new message).** The firmware warns at about 3.5 V (haptic + a `battery` event) and, below about 3.3 V under load for 5 s, stops capture exactly like a local press, refuses new `consent`/`start` (`invalid_state`), and powers off only once capture is confirmed off; the last event is a `state` event with `state:"off"`, as after hold 3 s. If the stop cannot be confirmed, the Band stays on with the REC LED lit (invariant 2). A Band below about 3.45 V at boot goes back to off without connecting. Thresholds and hysteresis are described in the bench notes (not published). This uses existing messages, kinds and states, so `talia-band/0.1` is unchanged and hosts need no change; the emulator does not model battery voltage.

`stopped` is a resting state that behaves like `idle`. A press does nothing in `fault`, `stopping` or `off`; `status` never changes state. `fault` keeps its code until `finalized` (or a stop with nothing to finalize) clears it.

Safety invariants, inherited from TALIA Key and enforced in firmware by a single capture gate (`sk_rec`):

1. `capture_active` implies `rec_indicator` (the LED pad is read back). A failed LED write refuses start or stops capture.
2. Stop is confirmed by state, never by a timeout.
3. There is no auto-resume after a reconnect or reboot. Reconnect means a new `connection_id`, `seq` reset to 1, and the host must query `status` and reconcile.
4. There is **no offline buffering in v0.1.** Link loss → `fault` → capture off. A bounded, encrypted, consent-gated buffer is a later identifier.
5. A local press while recording stops capture without the host (local escape).

## 4. Host responsibilities

- Show `armed`/`connecting` differently from confirmed `recording`. REC is only what the device reports.
- On `stop`: upload to the transcription service (`POST /v1/transcriptions`, bearer `svc_…`), then send `finalized` with the returned id. On upload failure, keep the audio locally and leave the session `stopping` (unresolved). Never claim delivery.
- On `flag`: store a mark `{session_id, t_ms, wall_time}`, pre-roll 60 s / post-roll 30 s, and send it with the upload's `marks` once the transcription service supports it.
- Keep tokens in the OS keychain. Never log audio, transcripts or tokens.

## 5. Audio framing

**BLE** (Omi DevKit compatible): each notification is `[packet_index u16 LE][frame_index u8][payload]`. Codec 0 carries raw PCM16 LE; codec 20 carries Opus frames.

**USB/TCP:** `{"type":"audio","stream":"session"|"ask","session_id":"…","chunk_seq":N,"codec":0,"sample_rate_hz":16000,"t_ms":…,"data":"<base64>"}`. Audio is sent only while capture is active in `recording` (`stream:"session"`) or `asking` (`stream:"ask"`). `chunk_seq` starts at 1 for each session and is shared by both streams; `t_ms` is the chunk's first sample. For codec 0, `data` is 20 ms of PCM16 LE (640 bytes); for codec 20 it is one Opus packet covering the same 20 ms, exactly as in a BLE payload (below). A missing `chunk_seq` is a lost 20 ms chunk: audio the device captured but did not deliver still uses up its `chunk_seq` (and `t_ms` keeps counting), so loss is always a gap and audio after it is never shifted in time.

The emulator uses **codec 0** (PCM16, 16 kHz, 20 ms = 640 bytes per chunk) by default and the fixtures are codec 0; `--codec 20` streams Opus from the firmware's own encoder ([`tools/band-emulator/README.md`](../tools/band-emulator/README.md)). The XIAO firmware streams **codec 20** by default (since 2026-12-09) and reports it in the codec characteristic, `hello.codec` and every snapshot. A `BAND_CODEC=0` build streams PCM16.

**Codec 20 on BLE.** Each notification payload (after the 3-byte header) is exactly one Opus packet ([RFC 6716](https://www.rfc-editor.org/rfc/rfc6716)) covering 20 ms: two 10 ms CELT frames (160 samples each at 16 kHz) behind one TOC byte. Code 1 means two equal-size frames. At the firmware's 32 kbit/s CBR, every packet is 79 bytes with TOC `0xB1` (config 22: CELT-only wideband 10 ms, mono). A host passes each payload to `opus_decode` as one packet and gets 320 samples. `frame_index` is 0 unless the packet is longer than the ATT payload (only before the MTU exchange), in which case its fragments are numbered from 0, as Omi does. `packet_index` counts notifications as for codec 0. No audio is sent once capture is off, and queued packets are dropped on a link change, so a host can see gaps but never late audio. **Every loss on a link is a gap in `packet_index`:** a packet the Band encodes but does not deliver (its 2.56 s queue overflowed and dropped the oldest packet, or a notification failed, in full or part way through a split) still uses up all the `packet_index` numbers its notifications would have had. Once the MTU is exchanged a missing index is one lost 20 ms packet; before it, a lost packet leaves a gap of its fragment count. The encoder restarts with each session, so a host starts a fresh decoder per session. Hosts that cannot decode Opus must say so instead of recording. The firmware's pinned test vector (packets, input and reference decode) is in [`protocol/fixtures/audio/`](../protocol/fixtures/audio/README.md) for host decoder tests.

## 6. Fixtures

`protocol/fixtures/*.jsonl` (owned by the firmware/protocol PR) hold canonical transcripts: happy session with a flag, denied stale `seq`, reused `request_id`, link loss → fault with no resume, ask, hold 3 s → off, battery, playback denied, local stop, armed timeout, REC LED fault and every denial code. Lines are `{"dir":"h2d"|"d2h"|"sim","msg":{…}}`; `sim` lines are physical stimuli (button gestures, link loss, time) that have no wire message. Each implementation's tests replay them. The line format, stimuli and denial codes are in [`protocol/README.md`](../protocol/README.md).
