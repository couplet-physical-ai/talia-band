# Codec 20 (Opus) test vector

The firmware's pinned Opus test vector (`firmware/band/host/test_main.c`, test `opus`) as files, so every host can
check its decoder against the Band's encoder. The firmware test regenerates the vector and fails if these files
differ; `BAND_OPUS_TV_WRITE=1 firmware/band/host/run_tests.sh opus` rewrites them after a deliberate change.

| File | Contents |
|---|---|
| `opus-tv.packets` | 150 Opus packets, each as `[length u16 LE][packet]`. Each packet is exactly one BLE audio payload (docs/protocol.md §5): 79 bytes, TOC `0xB1` (config 22, CELT-only wideband 10 ms, mono, code 1 = two equal-size frames), 20 ms = 320 samples. FNV-1a 64 over the packet bytes in order (lengths excluded): `0372b0a5b0db0168` |
| `opus-tv.input.pcm` | The encoder's input: 3 s (48,000 samples) of a deterministic synthetic signal (220 Hz + 1375 Hz, 3 Hz envelope; never real audio), PCM16 LE, 16 kHz mono |
| `opus-tv.decoded.pcm` | What the vendored fixed-point libopus 1.5.2 decoder (`firmware/vendor/opus`, `opus_decode` at 16 kHz mono, one call per packet, a fresh decoder) produces: 48,000 samples, PCM16 LE |

Encoder settings (`firmware/band/core/band_codec.c`): libopus 1.5.2 fixed point, `OPUS_APPLICATION_RESTRICTED_LOWDELAY`,
32 kbit/s CBR, complexity 3, signal voice, bandwidth wideband, two 10 ms frames repacketized into one packet.

How to compare:

- **Against `opus-tv.decoded.pcm`**: a decoder built from the same fixed-point libopus 1.5.2 source reproduces it
  bit for bit. Another decoder (float libopus, Apple AudioToolbox) is close but not bit-exact; check it with a
  signal-to-error ratio over the whole file and state the threshold in the test.
- **Against `opus-tv.input.pcm`**: the decoded audio lags the input by the encoder lookahead, 40 samples (2.5 ms),
  so compare `input[i]` with `decoded[i + 40]`, skipping the first 0.5 s (8,000 samples). The firmware measures
  20.0 dB and requires at least 15 dB.
